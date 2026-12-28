/* Sonic 2 web multiplayer client.
 *
 * Plays the role of the old UDP "Server.py" for the engine, but peer-to-peer:
 *   engine  <->  RSDKNet (this file)  <== WebRTC data channels ==>  RSDKNet  <->  engine
 * The host's copy runs the room logic (verification barrier etc.), the guest's copy just forwards packets.
 * The Cloudflare Worker is only used to find each other (room codes, lobby list, WebRTC handshake).
 *
 * Config (mp-config.js):  window.SONIC2_MP = { api: "https://sonic2-mp.<you>.workers.dev" }   (default "/mp")
 */
(function (root) {
  "use strict";

  // engine protocol (see RSDKv4/Networking.hpp)
  const CL_REQUEST_CODE = 0x00, CL_JOIN = 0x01, CL_DATA = 0x10, CL_DATA_VERIFIED = 0x11, CL_QUERY = 0x20, CL_LEAVE = 0xff;
  const SV_CODES = 0x00, SV_NEW_PLAYER = 0x01, SV_DATA = 0x10, SV_DATA_VERIFIED = 0x11, SV_RECEIVED = 0x20,
    SV_VERIFY_CLEAR = 0x21, SV_NO_ROOM = 0x81, SV_LEAVE = 0xff;
  const CONNECT_MAGIC = 0x1f2f3f4f;
  const CONNECT_TIMEOUT_MS = 20000;

  function createNet(env) {
    const cfg = Object.assign({ api: "/mp" }, env.cfg || {});
    const apiBase = cfg.api.replace(/\/+$/, "");
    const store = env.localStorage || { getItem() { return null; }, setItem() {} };
    const log = (...a) => { if (cfg.debug) console.log("[netplay]", ...a); };

    const rand32 = () => {
      const a = new Uint32Array(1);
      (env.crypto || root.crypto).getRandomValues(a);
      return a[0] || 1;
    };

    // ---------- persisted settings ----------
    const settings = { name: "", rname: "", pub: true };
    try { Object.assign(settings, JSON.parse(store.getItem("s2mp") || "{}")); } catch (e) {}
    const saveSettings = () => { try { store.setItem("s2mp", JSON.stringify(settings)); } catch (e) {} };

    // ---------- state ----------
    let myCode, game, inbox, role, roomCode, peerCode, ws, pc, rel, fast, hbTimer, connTimer;
    let paired, wsSignalQueue, remoteCandidates, remoteDescSet, iceServersP;
    let verifying, verified, vcopy, relay, pendingCode = null;
    const listeners = new Set();
    let status = { state: "idle", code: null, peer: null, error: null };

    const cleanWebName = (n) => String(n || "").replace(/(\s*\[(web|3ds|vita)\])+\s*$/i, "").trim();
    let peerPlat = "Web";
    const setStatus = (s) => { status = Object.assign({}, status, s); listeners.forEach((f) => { try { f(status); } catch (e) {} }); };

    function freshState() {
      myCode = rand32();
      game = new Uint8Array([0x53, 0x4f, 0x4e, 0x49, 0x43, 0x32, 0]); // "SONIC2"
      inbox = [];
      role = null; roomCode = 0; peerCode = 0;
      ws = pc = rel = fast = hbTimer = connTimer = null;
      paired = false; wsSignalQueue = []; remoteCandidates = []; remoteDescSet = false; iceServersP = null;
      verifying = false; verified = new Set(); vcopy = new Set(); relay = false;
    }
    freshState();

    // ---------- packet helpers ----------
    function mk(header, player, room, data) {
      data = data || new Uint8Array(0);
      const b = new Uint8Array(16 + data.length);
      const dv = new DataView(b.buffer);
      b[0] = header;
      b.set(game, 1);
      dv.setUint32(8, player >>> 0, true);
      dv.setUint32(12, room >>> 0, true);
      b.set(data, 16);
      return b;
    }
    const u32 = (b, o) => new DataView(b.buffer, b.byteOffset, b.byteLength).getUint32(o, true);
    function codesPayload(count, others) {
      const d = new Uint8Array(4 + others.length * 8);
      const dv = new DataView(d.buffer);
      dv.setUint32(0, count, true);
      others.forEach((c, i) => dv.setUint32(4 + i * 8, c >>> 0, true)); // upper 4 bytes of each 8-byte id stay 0
      return d;
    }
    const push = (pkt) => inbox.push(pkt);

    // ---------- network plumbing ----------
    const wsUrl = (path) => {
      let base = apiBase;
      if (!/^https?:/i.test(base)) base = (env.location ? env.location.origin : "") + base;
      return base.replace(/^http/i, "ws") + path;
    };

    async function getIce() {
      if (!iceServersP)
        iceServersP = env.fetch(apiBase + "/api/ice").then((r) => r.json()).then((j) => j.iceServers).catch(() => [{ urls: ["stun:stun.cloudflare.com:3478"] }]);
      return iceServersP;
    }

    function sendWs(obj) { try { if (ws && ws.readyState === 1) ws.send(JSON.stringify(obj)); } catch (e) {} }

    function closeLater(objs, ms) {
      setTimeout(() => objs.forEach((o) => { try { o && o.close(); } catch (e) {} }), ms);
    }

    // tear everything down. Lingers briefly so a final LEAVE packet can still go out.
    function reset() {
      const old = [ws, rel, fast, pc];
      if (hbTimer) clearInterval(hbTimer);
      if (connTimer) clearTimeout(connTimer);
      [ws, pc].forEach((o) => { if (o) { o.onmessage = o.onclose = o.onerror = o.onopen = o.onicecandidate = o.onconnectionstatechange = null; } });
      [rel, fast].forEach((o) => { if (o) o.onmessage = o.onclose = o.onopen = null; });
      closeLater(old, 400);
      freshState();
      setStatus({ state: "idle", code: null, peer: null, error: null });
    }

    function peerGone() {
      if (!role) return;
      if (paired) push(mk(SV_LEAVE, peerCode, roomCode));
      if (role === "host") { // host never reuses a match: engine goes back to the menu
        setStatus({ state: "idle", peer: null });
      }
    }

    // ---------- WebRTC ----------
    async function createPeer(initiator) {
      const ice = await getIce();
      if (relay) return;
      pc = new env.RTCPeerConnection({ iceServers: ice });
      pc.onicecandidate = (e) => { if (e.candidate) sendWs({ t: "sig", d: { ice: e.candidate.toJSON ? e.candidate.toJSON() : e.candidate } }); };
      pc.onconnectionstatechange = () => {
        log("pc", pc && pc.connectionState);
        if (!pc) return;
        if (pc.connectionState === "failed" || pc.connectionState === "closed") peerGone();
        else if (pc.connectionState === "disconnected") {
          const p = pc;
          setTimeout(() => { if (pc === p && p.connectionState === "disconnected") peerGone(); }, 5000);
        }
      };
      rel = pc.createDataChannel("rel", { negotiated: true, id: 0 });
      fast = pc.createDataChannel("fast", { negotiated: true, id: 1, ordered: false, maxRetransmits: 0 });
      rel.binaryType = fast.binaryType = "arraybuffer";
      const chans = [rel, fast];
      let opened = 0;
      chans.forEach((c) => {
        c.onopen = () => { if (++opened === 2) onChannelsOpen(); };
        c.onclose = () => peerGone();
        c.onmessage = (e) => onPeerMessage(e.data);
      });
      connTimer = setTimeout(() => { if (!paired) { log("connect timeout"); setStatus({ error: "timeout" }); } }, CONNECT_TIMEOUT_MS);
      if (initiator) {
        const offer = await pc.createOffer();
        if (relay || !pc) return;
        await pc.setLocalDescription(offer);
        sendWs({ t: "sig", d: { sdp: pc.localDescription.toJSON ? pc.localDescription.toJSON() : pc.localDescription } });
      }
      // signals that arrived while we were setting up
      const q = wsSignalQueue; wsSignalQueue = [];
      for (const d of q) await onSignal(d);
    }

    // Relay mode, for players without WebRTC (PS Vita): game packets travel over the signaling socket
    const peerNames = () => cleanWebName(cleanText(settings.name).slice(0, 24)) || "Player";
    const b64 = (b) => { let n = b.length; while (n > 16 && !b[n - 1]) n--; return btoa(String.fromCharCode.apply(null, b.subarray(0, n))); };
    function sendPeer(ch, pkt) {
      if (relay) return sendWs({ t: "sig", d: { relay: "pkt", p: b64(pkt) } });
      try { if (ch && ch.readyState === "open") ch.send(pkt); } catch (e) {}
    }
    function onRelay(d) {
      if (d.relay === "hi" && !paired) {
        relay = true;
        peerPlat = d.plat === "3DS" || d.plat === "PS3" ? d.plat : "Vita";
        sendWs({ t: "sig", d: { relay: "hi", code: myCode, n: peerNames() } });
        const p = pc, a = [rel, fast];
        if (p) p.onconnectionstatechange = null;
        a.forEach((c) => { if (c) c.onopen = c.onclose = c.onmessage = null; });
        pc = rel = fast = null;
        closeLater([p, ...a], 0);
        markPaired(d.code, true);
      } else if (d.relay === "chat" && relay && paired) {
        const now = Date.now(), text = cleanText(d.x);
        if (!text || now - lastChatIn < 300) return;
        lastChatIn = now;
        emitChat({ me: false, name: cleanWebName(cleanText(d.n).slice(0, 24)) || "Player", text, plat: peerPlat });
      } else if (d.relay === "pkt" && relay && paired) {
        const s = atob(d.p), pkt = new Uint8Array(Math.max(4096, s.length));
        for (let i = 0; i < s.length; i++) pkt[i] = s.charCodeAt(i);
        if (role === "host") hostReceive("R", pkt);
        else push(pkt);
      }
    }

    async function onSignal(d) {
      if (d.relay) return onRelay(d);
      if (relay) return;
      if (!pc) { wsSignalQueue.push(d); return; }
      try {
        if (d.sdp) {
          await pc.setRemoteDescription(d.sdp);
          remoteDescSet = true;
          if (d.sdp.type === "offer") {
            const ans = await pc.createAnswer();
            await pc.setLocalDescription(ans);
            sendWs({ t: "sig", d: { sdp: pc.localDescription.toJSON ? pc.localDescription.toJSON() : pc.localDescription } });
          }
          for (const c of remoteCandidates.splice(0)) await pc.addIceCandidate(c).catch(() => {});
        } else if (d.ice) {
          if (remoteDescSet) await pc.addIceCandidate(d.ice).catch(() => {});
          else remoteCandidates.push(d.ice);
        }
      } catch (e) { log("signal error", e); }
    }

    function onChannelsOpen() {
      log("channels open");
      // swap player ids over the reliable channel
      rel.send(JSON.stringify({ c: "hi", code: myCode }));
    }

    function markPaired(code, keepWs) {
          paired = true;
          if (connTimer) clearTimeout(connTimer);
          peerCode = code >>> 0;
          // signaling is no longer needed; closing the host's socket also takes the room off the public list
          const s = keepWs ? null : ws;
          if (!keepWs) ws = null;
          if (s) { s.onmessage = s.onclose = s.onerror = null; closeLater([s], 100); }
          if (hbTimer && !keepWs) { clearInterval(hbTimer); hbTimer = null; }
          if (role === "host") {
            push(mk(SV_NEW_PLAYER, peerCode, roomCode));
          } else {
            push(mk(SV_CODES, myCode, roomCode, codesPayload(2, [peerCode])));
          }
          if (!relay) peerPlat = "Web";
          setStatus({ state: "connected", peer: peerCode, plat: peerPlat });
    }

    function onPeerMessage(data) {
      if (typeof data === "string") {
        let m; try { m = JSON.parse(data); } catch (e) { return; }
        if (m.c === "hi" && !paired) {
          markPaired(m.code, false);
        } else if (m.c === "chat" && paired) {
          const now = Date.now();
          if (now - lastChatIn < 300) return; // ignore floods
          lastChatIn = now;
          const text = cleanText(m.t);
          if (text) emitChat({ me: false, name: cleanWebName(cleanText(m.n).slice(0, 24)) || "Player", text });
        }
        return;
      }
      const pkt = new Uint8Array(data);
      if (pkt.length < 16) return;
      if (role === "host") hostReceive("R", pkt);
      else push(pkt); // guest: already in server->client form
    }

    // ---------- host-side room logic (port of Server.py's Room.deliver for exactly two players) ----------
    const ids = () => new Set(paired ? ["L", "R"] : ["L"]);
    const codeOf = (p) => (p === "L" ? myCode : peerCode);
    const setEq = (a, b) => a.size === b.size && [...a].every((x) => b.has(x));

    function deliverTo(p, pkt) {
      if (p === "L") return push(pkt);
      sendPeer(pkt[0] === SV_DATA ? fast : rel, pkt);
    }

    function hostReceive(sender, pkt) {
      const h = pkt[0];
      if (h === CL_LEAVE) { // guest left: tell the host's engine
        if (sender === "R") { push(mk(SV_LEAVE, peerCode, roomCode)); }
        return;
      }
      if (h !== CL_DATA && h !== CL_DATA_VERIFIED && h !== CL_QUERY) return;
      let queueSends = false, payload = null;
      const players = ids();
      if (h === CL_DATA_VERIFIED || h === CL_QUERY) {
        if (!vcopy.size) vcopy = new Set(players);
        vcopy.add(sender);
        if (h === CL_DATA_VERIFIED) {
          verifying = true;
          verified.add(sender);
        } else if (!verifying) {
          verified = new Set(players); // querying while nothing is pending: treat as "everyone is ready"
        }
        if (setEq(vcopy, verified)) {
          queueSends = true;
          payload = new Uint8Array(verified.size * 8);
          const dv = new DataView(payload.buffer);
          let i = 0;
          for (const p of verified) dv.setUint32(8 * i++, codeOf(p) >>> 0, true);
          verified = new Set(); vcopy = new Set(); verifying = false;
        } else {
          deliverTo(sender, mk(SV_RECEIVED, codeOf(sender), roomCode));
        }
      }
      if (h !== CL_QUERY) for (const p of players) if (p !== sender) deliverTo(p, pkt);
      if (queueSends) for (const p of players) deliverTo(p, mk(SV_VERIFY_CLEAR, codeOf(p), roomCode, payload));
    }

    // ---------- host / join ----------
    function openWs(path, onMsg, onFail) {
      let opened = false;
      const sock = new env.WebSocket(wsUrl(path));
      sock.onopen = () => { opened = true; };
      sock.onmessage = (e) => { if (sock === ws) { try { onMsg(JSON.parse(e.data)); } catch (err) { log(err); } } };
      sock.onclose = () => { if (sock === ws && !paired) onFail(opened); };
      sock.onerror = () => {};
      return sock;
    }

    function startHost(mask, bits) {
      if (role) return;
      role = "host";
      setStatus({ state: "opening", error: null });
      const name = cleanWebName(settings.name) || "Player";
      ws = openWs(
        `/ws/host?mask=${mask >>> 0}&bits=${bits >>> 0}&name=${encodeURIComponent(name)}&rname=${encodeURIComponent(settings.rname || "")}&pub=${settings.pub ? 1 : 0}`,
        async (m) => {
          if (m.t === "hello") {
            roomCode = parseInt(m.code, 16) >>> 0;
            push(mk(SV_CODES, myCode, roomCode, codesPayload(1, [])));
            setStatus({ state: "hosting", code: m.code });
            hbTimer = setInterval(() => sendWs({ t: "hb", name: cleanWebName(settings.name) || "Player", rname: settings.rname || "", pub: !!settings.pub }), 30000);
          } else if (m.t === "peer-joined") {
            remoteDescSet = false; remoteCandidates = [];
            setStatus({ state: "connecting" });
            await createPeer(false);
          } else if (m.t === "sig") await onSignal(m.d);
          else if (m.t === "peer-left") {
            // guest dropped before the connection was established: keep waiting for someone else
            if (relay) peerGone();
            else if (!paired) { const p = pc, a = [rel, fast]; pc = rel = fast = null; closeLater([p, ...a], 100); setStatus({ state: "hosting" }); }
          }
        },
        () => {
          // lost the signaling socket before anyone connected: the engine's own retry timer will report the failure
          setStatus({ state: "idle", error: "lobby" });
          if (!roomCode) role = null;
        }
      );
    }

    function startGuest(code) {
      if (role === "guest") return;
      role = "guest";
      roomCode = code >>> 0;
      setStatus({ state: "connecting", code: code.toString(16).toUpperCase().padStart(8, "0"), error: null });
      ws = openWs(
        `/ws/join/${(code >>> 0).toString(16).toUpperCase().padStart(8, "0")}`,
        async (m) => {
          if (m.t === "hello") await createPeer(true);
          else if (m.t === "sig") await onSignal(m.d);
          else if (m.t === "error") {
            if (m.reason === "full") push(mk(SV_CODES, myCode, roomCode, codesPayload(3, [])));
            else push(mk(SV_NO_ROOM, myCode, roomCode));
            setStatus({ state: "idle", error: m.reason });
          } else if (m.t === "host-left" && relay) {
            peerGone();
          } else if (m.t === "host-left" && !paired) {
            push(mk(SV_NO_ROOM, myCode, roomCode));
          }
        },
        (opened) => { if (!opened) log("could not reach lobby server"); }
      );
    }

    // ---------- engine interface ----------
    function fromEngine(b) {
      const header = b[0], player = u32(b, 8), room = u32(b, 12);
      if (b.length >= 7) game.set(b.subarray(1, 7));
      switch (header) {
        case CL_REQUEST_CODE: {
          if (!player) { if (room === CONNECT_MAGIC) push(mk(SV_CODES, myCode, 0)); return; }
          if (role === "host" && roomCode) { push(mk(SV_CODES, myCode, roomCode, codesPayload(paired ? 2 : 1, paired ? [peerCode] : []))); return; }
          if (role) return;
          const d = b.subarray(16);
          startHost(d.length >= 4 ? u32(d, 0) : 0, d.length >= 8 ? u32(d, 4) : 0);
          return;
        }
        case CL_JOIN: startGuest(room); return;
        case CL_DATA: case CL_DATA_VERIFIED: case CL_QUERY: {
          if (role === "host") hostReceive("L", b);
          else if (role === "guest" && paired) {
            sendPeer(header === CL_DATA ? fast : rel, b);
          }
          return;
        }
        case CL_LEAVE: {
          if (paired) sendPeer(rel, b);
          return; // reset() (called right after by the engine) closes everything
        }
      }
    }

    function toEngine() { return inbox.length ? inbox.shift() : null; }

    // ---------- chat (peer to peer, over the reliable data channel; the server never sees it) ----------
    const chatListeners = new Set();
    let lastChatIn = 0;
    const cleanText = (t) => String(t == null ? "" : t).replace(/[\u0000-\u001f\u007f]/g, " ").replace(/\s+/g, " ").trim().slice(0, 200);
    const emitChat = (m) => chatListeners.forEach((f) => { try { f(m); } catch (e) {} });
    function sendChat(text) {
      text = cleanText(text);
      if (!text || !paired || (!relay && (!rel || rel.readyState !== "open"))) return false;
      const name = cleanWebName(cleanText(settings.name).slice(0, 24)) || "Player";
      if (relay) sendWs({ t: "sig", d: { relay: "chat", n: name, x: text } });
      else try { rel.send(JSON.stringify({ c: "chat", n: name, t: text })); } catch (e) { return false; }
      emitChat({ me: true, name, text });
      return true;
    }

    // ---------- lobby ----------
    async function listRooms() {
      const r = await env.fetch(apiBase + "/api/rooms");
      if (!r.ok) throw new Error("lobby " + r.status);
      return (await r.json()).rooms || [];
    }
    function setPendingCode(hexCode) {
      const c = String(hexCode || "").replace(/^0x/i, "").trim().toUpperCase();
      if (!/^[0-9A-F]{1,8}$/.test(c)) return false;
      pendingCode = c.padStart(8, "0");
      return true;
    }
    function takePendingCode() { const c = pendingCode; pendingCode = null; return c; }
    function copyText(t) { try { env.navigator && env.navigator.clipboard && env.navigator.clipboard.writeText(t); } catch (e) {} }

    return {
      // engine side
      reset, fromEngine, toEngine, takePendingCode, copyText,
      // page side
      listRooms, setPendingCode, settings, saveSettings, sendChat,
      onchat: (f) => { chatListeners.add(f); return () => chatListeners.delete(f); },
      onstatus: (f) => { listeners.add(f); f(status); return () => listeners.delete(f); },
      get status() { return status; },
      get peekPending() { return pendingCode; },
      _debug: { get role() { return role; }, get paired() { return paired; }, get myCode() { return myCode; } },
    };
  }

  root.createRSDKNet = createNet;

  // ---------------------------------------------------------------------------------------------------------
  // Browser wiring + lobby UI
  if (typeof window !== "undefined" && window === root && root.document) {
    const net = createNet({
      cfg: root.SONIC2_MP, WebSocket: root.WebSocket, RTCPeerConnection: root.RTCPeerConnection, fetch: root.fetch.bind(root),
      localStorage: root.localStorage, location: root.location, navigator: root.navigator, crypto: root.crypto,
    });
    root.RSDKNet = net;

    // keep typing in the lobby's text boxes away from the game's keyboard handling
    ["keydown", "keyup", "keypress"].forEach((t) =>
      root.addEventListener(t, (e) => { const n = e.target && e.target.tagName; if (n === "INPUT" || n === "TEXTAREA") e.stopImmediatePropagation(); }, true)
    );

    const css = `
#mpBtn{position:absolute;top:6px;right:90px;opacity:.35;padding:4px 10px}#mpBtn:hover,#mpBtn.on{opacity:1}
#lobby{position:absolute;top:40px;right:6px;width:min(340px,calc(100vw - 12px));max-height:calc(100vh - 56px);overflow:auto;background:var(--card);color:var(--fg);padding:12px;border-radius:10px;display:none;z-index:20;font-size:14px}
#lobby h3{margin:0 0 8px;font-size:15px}#lobby .row{display:flex;gap:6px;align-items:center;flex-wrap:wrap;margin:6px 0}#lobby input[type=text]{flex:1;min-width:0}
#lobby .room{display:flex;gap:8px;align-items:center;padding:6px 0;border-top:1px solid rgba(255,255,255,.12)}#lobby .room b{flex:1;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
#lobby code{font:600 13px ui-monospace,monospace;color:var(--ac)}#lobby .st{background:rgba(0,0,0,.25);border-radius:8px;padding:8px;margin:6px 0}#lobby .how{color:var(--mut);font-size:12px;line-height:1.4}
#lobby small{color:var(--mut)}
#chatBtn{position:absolute;top:6px;right:134px;opacity:.35;padding:4px 10px}#chatBtn:hover,#chatBtn.on{opacity:1}
#chat{position:absolute;top:40px;right:6px;width:min(340px,calc(100vw - 12px));background:var(--card);color:var(--fg);padding:12px;border-radius:10px;display:none;z-index:20;font-size:14px}
#chat h3{margin:0 0 4px;font-size:15px}#chat .log{height:min(220px,35vh);overflow:auto;background:rgba(0,0,0,.25);border-radius:8px;padding:8px;margin:8px 0;word-break:break-word}
#chat .log div{margin:2px 0}#chat .log b{color:var(--ac)}#chat .log .me b{color:var(--ok)}#chat .log .sys{color:var(--mut);font-style:italic}
#chat form{display:flex;gap:6px}#chat input[type=text]{flex:1;min-width:0}
#chatToast{position:absolute;top:8px;left:8px;max-width:min(70vw,420px);background:var(--card);color:var(--fg);padding:6px 10px;border-radius:8px;display:none;z-index:20;font-size:14px;pointer-events:none;word-break:break-word}`;
    const style = document.createElement("style"); style.textContent = css; document.head.appendChild(style);

    const game = document.getElementById("game") || document.body;
    const btn = document.createElement("button");
    btn.id = "mpBtn"; btn.className = "g"; btn.textContent = "🌐"; btn.title = "Multiplayer lobby";
    const panel = document.createElement("div");
    panel.id = "lobby";
    panel.innerHTML = `<h3>🌐 Multiplayer</h3>
<div class="row"><small>Your name</small><input type="text" id="mpName" maxlength="24" placeholder="Player"></div>
<div class="row"><small>Room name</small><input type="text" id="mpRName" maxlength="24" placeholder="My room"></div>
<div class="row"><label><input type="checkbox" id="mpPub"> Public room (shown in the list)</label></div>
<div class="row"><small id="mpPubNote"></small></div>
<div class="st" id="mpSt"></div>
<div class="how">Host: in the game choose <b>2P VS → Host</b> and share the code.<br>Join: pick a room below (or type a code), then in the game choose <b>2P VS → Join → Paste → Join Room</b>.</div>
<div class="row"><b>Open rooms</b><button class="g" id="mpRef" style="margin-left:auto;padding:4px 10px">Refresh</button></div>
<div id="mpList"><small>Loading…</small></div>
<div class="row"><input type="text" id="mpCode" maxlength="8" placeholder="Room code"><button id="mpUse">Use code</button></div>`;
    game.appendChild(btn); game.appendChild(panel);

    // ----- chat UI -----
    const chatBtn = document.createElement("button");
    chatBtn.id = "chatBtn"; chatBtn.className = "g"; chatBtn.textContent = "💬"; chatBtn.title = "Chat with the other player";
    const chatPanel = document.createElement("div");
    chatPanel.id = "chat";
    chatPanel.innerHTML = `<h3>💬 Chat</h3><small>Only the player you're matched with can see these messages.</small>
<div class="log" id="chatLog"></div>
<form id="chatForm" autocomplete="off"><input type="text" id="chatIn" maxlength="200" placeholder="Type a message…" enterkeyhint="send"><button type="submit">Send</button></form>`;
    const chatToastEl = document.createElement("div");
    chatToastEl.id = "chatToast";
    game.appendChild(chatBtn); game.appendChild(chatPanel); game.appendChild(chatToastEl);
    const chatLog = chatPanel.querySelector("#chatLog"), chatIn = chatPanel.querySelector("#chatIn");
    let unread = 0, prevState = "idle", lastSend = 0, toastTimer = null;
    const chatOpen = () => chatPanel.style.display === "block";
    const badge = () => { chatBtn.textContent = unread ? "💬 " + unread : "💬"; chatBtn.classList.toggle("on", unread > 0 || prevState === "connected"); };
    function addLine(kind, name, text, peer = "Web") {
      const d = document.createElement("div");
      d.className = kind;
      if (kind === "sys") d.textContent = text;
      else { const b = document.createElement("b"); b.append(name + " ", tagEl(kind === "me" ? "Web" : peer), ": "); d.appendChild(b); d.appendChild(document.createTextNode(text)); }
      chatLog.appendChild(d);
      while (chatLog.childNodes.length > 100) chatLog.removeChild(chatLog.firstChild);
      chatLog.scrollTop = chatLog.scrollHeight;
    }
    net.onchat((m) => {
      addLine(m.me ? "me" : "them", m.me ? "You" : m.name, m.text, m.plat);
      if (!m.me && !chatOpen()) {
        unread++; badge();
        chatToastEl.textContent = ""; chatToastEl.append(m.name + " ", tagEl(m.plat || "Web"), ": " + m.text); chatToastEl.style.display = "block";
        clearTimeout(toastTimer); toastTimer = setTimeout(() => (chatToastEl.style.display = "none"), 5000);
      }
    });
    net.onstatus((s) => {
      if (s.state === "connected" && prevState !== "connected") { chatLog.textContent = ""; addLine("sys", "", "Connected. Say hi!"); }
      else if (prevState === "connected" && s.state !== "connected") addLine("sys", "", "The other player left.");
      prevState = s.state; badge();
    });
    chatPanel.querySelector("#chatForm").onsubmit = (e) => {
      e.preventDefault();
      if (!chatIn.value.trim()) return;
      const now = Date.now();
      if (now - lastSend < 500) return;
      if (net.sendChat(chatIn.value)) { chatIn.value = ""; lastSend = now; }
      else addLine("sys", "", "Chat works once you're connected to another player.");
    };
    chatBtn.onclick = () => {
      const open = !chatOpen();
      chatPanel.style.display = open ? "block" : "none";
      if (open) { panel.style.display = "none"; clearInterval(timer); unread = 0; badge(); chatToastEl.style.display = "none"; chatLog.scrollTop = chatLog.scrollHeight; }
    };
    const $ = (id) => panel.querySelector("#" + id);

    $("mpName").value = net.settings.name || "";
    $("mpPub").checked = !!net.settings.pub;
    $("mpRName").value = net.settings.rname || "";
    $("mpRName").onchange = () => { net.settings.rname = $("mpRName").value.trim().slice(0, 24); net.saveSettings(); };
    const pubNote = () => { $("mpPubNote").textContent = net.settings.pub ? "Anyone can see and join this room from the list." : "Private: only people you give the room code to can join."; };
    pubNote();
    $("mpName").onchange = () => { net.settings.name = $("mpName").value.trim().slice(0, 24); net.saveSettings(); };
    $("mpPub").onchange = () => { net.settings.pub = $("mpPub").checked; net.saveSettings(); pubNote(); };

    const toastMsg = (t) => { const el = document.getElementById("toast"); if (!el) return; el.textContent = t; el.style.display = "block"; clearTimeout(toastMsg.t); toastMsg.t = setTimeout(() => (el.style.display = "none"), 3500); };
    const TAG_COLORS = { Web: "#4fc3f7", "3DS": "#ff6b6b", Vita: "#c792ff", PS3: "#70e070" };
    const tag = (p) => `<span style="color:${TAG_COLORS[p]};font-weight:700">[${p}]</span>`;
    const splitTag = (n) => {
      // the second form covers a server that strips the brackets
      const m = /^(.*?)\s*\[(3DS|Vita|PS3)\]$/.exec(n) || /^(Player) (3DS|Vita|PS3)$/.exec(n);
      return m ? { name: m[1] || "Player", plat: m[2] } : { name: cleanWebName(n) || "Player", plat: "Web" };
    };
    const tagEl = (p) => { const t = document.createElement("span"); t.textContent = "[" + p + "]"; t.style.color = TAG_COLORS[p]; t.style.fontWeight = "700"; return t; };
    const esc = (s) => String(s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));

    net.onstatus((s) => {
      let h;
      if (s.state === "hosting") h = `Hosting ${net.settings.pub ? "a public" : "a private"} room${net.settings.rname ? " “" + esc(net.settings.rname) + "”" : ""}<br>Code: <code>${s.code}</code> <button class="g" id="mpCopy" style="padding:2px 8px">Copy</button><br><small>Waiting for a player…</small>`;
      else if (s.state === "opening") h = "Opening room…";
      else if (s.state === "connecting") h = "Connecting…";
      else if (s.state === "connected") h = "✅ Connected to the other player " + tag(s.plat || "Web");
      else if (s.error === "no_room") h = "That room doesn't exist (any more).";
      else if (s.error === "full") h = "That room is full.";
      else if (s.error === "lobby") h = "Couldn't reach the multiplayer server.";
      else h = "Not in a room.";
      $("mpSt").innerHTML = h;
      const c = $("mpCopy"); if (c) c.onclick = () => { net.copyText(s.code); toastMsg("Room code copied"); };
      btn.classList.toggle("on", s.state === "hosting" || s.state === "connected");
    });

    async function refresh() {
      const el = $("mpList");
      try {
        const rooms = await net.listRooms();
        if (!rooms.length) { el.innerHTML = "<small>No public rooms right now. Host one!</small>"; return; }
        el.innerHTML = rooms.map((r) => `<div class="room"><b>${esc(r.name || "Room")}<br><small>${esc(splitTag(r.host || "").name)} ${tag(splitTag(r.host || "").plat)}</small></b><code>${r.code}</code><small>${r.players}/${r.max}</small><button data-c="${r.code}" ${r.players >= r.max ? "disabled" : ""}>Join</button></div>`).join("");
        el.querySelectorAll("button[data-c]").forEach((b) => (b.onclick = () => pick(b.dataset.c)));
      } catch (e) { el.innerHTML = "<small>Couldn't load the room list.</small>"; }
    }
    function pick(code) {
      if (!net.setPendingCode(code)) return toastMsg("That isn't a valid room code");
      net.copyText(code);
      $("mpCode").value = code;
      toastMsg("Code ready! In the game: 2P VS → Join → Paste → Join Room");
    }
    $("mpRef").onclick = refresh;
    $("mpUse").onclick = () => pick($("mpCode").value);
    let timer = null;
    btn.onclick = () => {
      const open = panel.style.display !== "block";
      panel.style.display = open ? "block" : "none";
      if (open) chatPanel.style.display = "none";
      clearInterval(timer);
      if (open) { refresh(); timer = setInterval(refresh, 10000); }
    };
  }
})(typeof window !== "undefined" ? window : globalThis);
