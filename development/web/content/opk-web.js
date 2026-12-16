/*
 * SPDX-FileCopyrightText: Copyright 2025-2026 Arm Limited and/or its affiliates
 * SPDX-License-Identifier: Apache-2.0
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *     https://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

// development/web/src/webrtc_client.js
var MAX_RTP_TIMESTAMP = 4294967295;
var MAX_FRAME_METADATA_ENTRIES = 64;
var FRAME_METADATA_MAX_AGE_MS = 2e3;
var ICE_DISCONNECT_GRACE_MS = 1e4;
function createWebRtcClient(config) {
  return new WebRtcClient(config);
}
async function dumpSelectedCandidatePair(pc) {
  if (!pc || typeof pc.getStats !== "function")
    return;
  const stats = await pc.getStats();
  let selectedPair = null;
  const localCandidates = /* @__PURE__ */ new Map();
  const remoteCandidates = /* @__PURE__ */ new Map();
  stats.forEach((report) => {
    if (report.type === "local-candidate") {
      localCandidates.set(report.id, report);
    }
    if (report.type === "remote-candidate") {
      remoteCandidates.set(report.id, report);
    }
    if (report.type === "candidate-pair" && report.selected) {
      selectedPair = report;
    }
  });
  if (!selectedPair) {
    console.log("No selected ICE candidate pair yet");
    return;
  }
  const local = localCandidates.get(selectedPair.localCandidateId);
  const remote = remoteCandidates.get(selectedPair.remoteCandidateId);
  console.log("SELECTED ICE PAIR:", selectedPair);
  console.log("LOCAL CANDIDATE:", local);
  console.log("REMOTE CANDIDATE:", remote);
}
async function dumpAllCandidatePairs(pc) {
  if (!pc || typeof pc.getStats !== "function")
    return;
  const stats = await pc.getStats();
  stats.forEach((report) => {
    if (report.type === "candidate-pair") {
      console.log("CANDIDATE PAIR:", report);
    }
  });
}
var WebRtcClient = class {
  constructor(config) {
    this.video = requireConfig(config, "video");
    this.signalingUrl = requireConfig(config, "signalingUrl");
    this.WebSocketFactory = requireConfig(config, "WebSocketFactory");
    this.RTCPeerConnectionFactory = requireConfig(config, "RTCPeerConnectionFactory");
    this.MediaStreamFactory = requireConfig(config, "MediaStreamFactory");
    this.RTCSessionDescriptionFactory = config.RTCSessionDescriptionFactory || ((description) => description);
    this.RTCIceCandidateFactory = config.RTCIceCandidateFactory || ((candidate) => candidate);
    this.frameTimeoutMs = config.frameTimeoutMs ?? 3e4;
    this.reconnectDelayMs = config.reconnectDelayMs ?? 1e3;
    this.maxReconnectDelayMs = config.maxReconnectDelayMs ?? 15e3;
    this.backoffFactor = config.backoffFactor ?? 1.1;
    this.logFrameHeartbeats = config.logFrameHeartbeats ?? false;
    this.iceServers = config.iceServers || [{ urls: "stun:stun.l.google.com:19302" }];
    this.setTimeout = config.setTimeout || globalThis.setTimeout.bind(globalThis);
    this.clearTimeout = config.clearTimeout || globalThis.clearTimeout.bind(globalThis);
    this.now = config.now || (() => Date.now());
    this.openState = config.webSocketOpenState ?? 1;
    this.connectingState = config.webSocketConnectingState ?? 0;
    this.logger = config.logger || (() => {
    });
    this.onStatus = config.onStatus || (() => {
    });
    this.onRemoteTrack = config.onRemoteTrack || (() => {
    });
    this.onVideoFrame = config.onVideoFrame || (() => {
    });
    this.generation = 0;
    this.session = null;
    this.restartTimer = null;
    this.started = false;
    this.paused = false;
    this.statusError = "";
    this.currentReconnectDelayMs = this.reconnectDelayMs;
  }
  start() {
    if (this.started)
      return;
    this.started = true;
    this.statusError = "";
    this.startNewSession("initial start");
  }
  reconnectNow(reason = "manual reconnect") {
    this.currentReconnectDelayMs = this.reconnectDelayMs;
    this.cancelRestartTimer();
    this.restartNow(reason);
  }
  stop() {
    this.started = false;
    this.cancelRestartTimer();
    this.closeCurrentSession("stop");
  }
  setPaused(paused) {
    const wasPaused = this.paused;
    this.paused = Boolean(paused);
    const session = this.session;
    if (!this.isCurrent(session))
      return;
    if (this.paused) {
      if (session.frameWatchdogTimer)
        this.clearTimeout(session.frameWatchdogTimer);
      session.frameWatchdogTimer = null;
      return;
    }
    if (wasPaused && session.receivingVideo)
      this.markFrameHeartbeat(session, "feed resumed");
  }
  getDebugState() {
    return {
      generation: this.generation,
      hasSession: Boolean(this.session),
      restartTimerCount: this.restartTimer ? 1 : 0
    };
  }
  startNewSession(reason) {
    if (!this.started)
      return;
    this.closeCurrentSession(reason);
    const generation = ++this.generation;
    const remoteStream = this.MediaStreamFactory();
    const session = {
      generation,
      reason,
      pc: null,
      ws: null,
      remoteStream,
      closed: false,
      intentionalClose: false,
      receivingVideo: false,
      hasVideoFrame: false,
      lastFrameAt: this.now(),
      lastVideoTime: this.video.currentTime || 0,
      frameCallbackHandle: null,
      fallbackTimer: null,
      frameWatchdogTimer: null,
      iceDisconnectTimer: null,
      loadedDataHandler: null,
      frameMetadata: /* @__PURE__ */ new Map(),
      videoTimestamp: null
    };
    this.session = session;
    this.resetVideoElement(remoteStream);
    this.log(`Starting WebRTC session generation ${generation}: ${reason}`);
    const message2 = this.statusError || "Connecting\u2026";
    this.onStatus("connecting", "Connecting", message2);
    session.pc = this.createPeerConnection(session);
    session.ws = this.createSignalingSocket(session);
  }
  createPeerConnection(session) {
    const pc = this.RTCPeerConnectionFactory({
      iceServers: this.iceServers
    });
    pc.addTransceiver("video", { direction: "recvonly" });
    pc.addTransceiver("audio", { direction: "recvonly" });
    pc.onicecandidate = (event) => {
      if (!this.isCurrent(session) || !event.candidate)
        return;
      console.log("Candidate: " + event.candidate.candidate);
      if (session.ws && session.ws.readyState === this.openState) {
        try {
          this.log("Sending ICE candidate");
          session.ws.send(JSON.stringify({ type: "candidate", ice: event.candidate }));
        } catch (err) {
          this.log(`Error sending ICE candidate: ${formatError(err)}`, "error");
          this.scheduleRestart(session, "candidate send failed");
        }
      }
    };
    pc.ontrack = (event) => {
      if (!this.isCurrent(session))
        return;
      this.log(`Received track kind=${event.track.kind}`);
      session.remoteStream.addTrack(event.track);
      this.attachRemoteStream(session.remoteStream);
      this.onRemoteTrack(event.track);
      if (event.track.kind === "video") {
        session.receivingVideo = true;
        this.observeVideoTrack(session, event.track);
        this.startVideoPlayback(session);
        this.markFrameHeartbeat(session, "video track attached");
        if (!session.hasVideoFrame && !this.statusError) {
          this.onStatus("connecting", "Connecting", "Waiting for video\u2026");
        }
      }
    };
    pc.oniceconnectionstatechange = () => {
      if (!this.isCurrent(session))
        return;
      this.setTimeout(() => {
        if (this.isCurrent(session)) {
          dumpSelectedCandidatePair(pc).catch(() => {
          });
        }
      }, 1e3);
      this.setTimeout(() => {
        if (this.isCurrent(session)) {
          dumpAllCandidatePairs(pc).catch(() => {
          });
        }
      }, 3e3);
      const state2 = pc.iceConnectionState;
      this.log(`ICE connection state: ${state2}`);
      if (state2 === "connected" || state2 === "completed") {
        if (session.iceDisconnectTimer) {
          this.clearTimeout(session.iceDisconnectTimer);
          session.iceDisconnectTimer = null;
          this.log("ICE recovered during disconnect grace period.");
        }
        if (!session.hasVideoFrame && !this.statusError) {
          this.onStatus("connecting", "Connecting", "Waiting for video\u2026");
        }
      } else if (state2 === "disconnected") {
        if (!session.iceDisconnectTimer) {
          this.log(`ICE disconnected; waiting ${ICE_DISCONNECT_GRACE_MS}ms for recovery.`);
          session.iceDisconnectTimer = this.setTimeout(() => {
            session.iceDisconnectTimer = null;
            if (this.isCurrent(session) && pc.iceConnectionState === "disconnected")
              this.scheduleRestart(session, "ICE disconnected");
          }, ICE_DISCONNECT_GRACE_MS);
        }
      } else if (state2 === "failed") {
        this.scheduleRestart(session, `ICE ${state2}`);
      }
    };
    pc.onicegatheringstatechange = () => {
      if (this.isCurrent(session))
        this.log(`ICE gathering state: ${pc.iceGatheringState}`);
    };
    pc.onsignalingstatechange = () => {
      if (this.isCurrent(session))
        this.log(`Signaling state: ${pc.signalingState}`);
    };
    return pc;
  }
  createSignalingSocket(session) {
    this.log(`Connecting to signaling: ${this.signalingUrl}`);
    const ws = this.WebSocketFactory(this.signalingUrl);
    ws.onopen = () => {
      if (!this.isCurrent(session))
        return;
      this.log("Signaling WebSocket open");
      this.currentReconnectDelayMs = this.reconnectDelayMs;
      this.startOffer(session);
    };
    ws.onmessage = async (event) => {
      if (!this.isCurrent(session))
        return;
      let data;
      try {
        data = JSON.parse(event.data);
      } catch (err) {
        this.log(`Invalid signaling message: ${formatError(err)}`, "error");
        this.scheduleRestart(session, "invalid signaling message");
        return;
      }
      if (data.type === "frame-metadata") {
        const timestamp = data.rtp_timestamp;
        if (Number.isInteger(timestamp) && timestamp >= 0 && timestamp <= MAX_RTP_TIMESTAMP) {
          if (timestamp === session.videoTimestamp) {
            this.onVideoFrame(data);
          } else {
            session.frameMetadata.set(timestamp, { message: data, receivedAt: this.now() });
            while (session.frameMetadata.size > MAX_FRAME_METADATA_ENTRIES) {
              session.frameMetadata.delete(session.frameMetadata.keys().next().value);
            }
          }
        }
        return;
      }
      this.log(`Received signaling message: ${data.type}`);
      try {
        if (data.type === "answer") {
          await session.pc.setRemoteDescription(
            this.RTCSessionDescriptionFactory({ type: "answer", sdp: data.sdp })
          );
          if (!this.isCurrent(session))
            return;
          if (!session.hasVideoFrame && !this.statusError) {
            this.onStatus("connecting", "Connecting", "Waiting for video\u2026");
          }
        } else if (data.type === "candidate" && data.ice) {
          if (!data.ice.candidate) {
            this.log("End of candidates");
            return;
          }
          await session.pc.addIceCandidate(this.RTCIceCandidateFactory(data.ice));
        }
      } catch (err) {
        this.log(`Error handling signaling message: ${formatError(err)}`, "error");
        this.scheduleRestart(session, "signaling message failed");
      }
    };
    ws.onerror = (err) => {
      if (this.isCurrent(session)) {
        this.log(`Signaling WebSocket error: ${formatError(err)}`, "error");
        this.statusError = "Signaling unavailable. Check server.";
        this.onStatus("disconnected", "Disconnected", this.statusError);
      }
    };
    ws.onclose = () => {
      if (!this.isCurrent(session) || session.intentionalClose)
        return;
      this.log("Signaling WebSocket closed. Scheduling reconnect.");
      const delay = this.nextReconnectDelay();
      this.scheduleRestart(session, "signaling closed", delay);
    };
    return ws;
  }
  async startOffer(session) {
    if (!this.isCurrent(session) || !session.ws || session.ws.readyState !== this.openState)
      return;
    try {
      const message2 = this.statusError || "Negotiating\u2026";
      this.onStatus("connecting", "Connecting", message2);
      const offer = await session.pc.createOffer();
      if (!this.isCurrent(session))
        return;
      this.log("Created offer");
      await session.pc.setLocalDescription(offer);
      if (!this.isCurrent(session))
        return;
      this.log("Set local description with offer");
      session.ws.send(JSON.stringify({ type: "offer", sdp: session.pc.localDescription.sdp }));
    } catch (err) {
      if (!this.isCurrent(session))
        return;
      this.log(`Error during WebRTC offer: ${formatError(err)}`, "error");
      this.scheduleRestart(session, "offer failed");
    }
  }
  observeVideoTrack(session, track) {
    track.onmute = () => {
      if (this.isCurrent(session))
        this.log("Video track muted");
    };
    track.onunmute = () => {
      if (!this.isCurrent(session))
        return;
      this.log("Video track unmuted");
      this.startVideoPlayback(session);
      this.markFrameHeartbeat(session, "video track unmuted");
    };
    track.onended = () => {
      if (!this.isCurrent(session))
        return;
      this.log("Video track ended");
      this.scheduleRestart(session, "video track ended");
    };
    if (typeof this.video.requestVideoFrameCallback === "function") {
      const watchFrames = () => {
        if (!this.isCurrent(session))
          return;
        session.frameCallbackHandle = this.video.requestVideoFrameCallback((_now, frame) => {
          if (!this.isCurrent(session))
            return;
          this.markFrameHeartbeat(session, "video frame");
          const timestamp = frame?.rtpTimestamp;
          session.videoTimestamp = timestamp;
          const match = session.frameMetadata.get(timestamp);
          session.frameMetadata.delete(timestamp);
          this.onVideoFrame(match && this.now() - match.receivedAt < FRAME_METADATA_MAX_AGE_MS ? match.message : null);
          watchFrames();
        });
      };
      watchFrames();
    } else if (this.frameTimeoutMs > 0) {
      this.observeCurrentTimeFallback(session);
    } else {
      session.loadedDataHandler = () => {
        if (!this.isCurrent(session) || !this.video.videoWidth)
          return;
        session.hasVideoFrame = true;
        this.statusError = "";
        this.onStatus("connected", "Connected", "Connected");
      };
      this.video.addEventListener("loadeddata", session.loadedDataHandler);
    }
  }
  observeCurrentTimeFallback(session) {
    const intervalMs = Math.min(500, Math.max(100, Math.floor(this.frameTimeoutMs / 4)));
    const tick = () => {
      if (!this.isCurrent(session))
        return;
      const currentTime = this.video.currentTime || 0;
      if (currentTime !== session.lastVideoTime) {
        session.lastVideoTime = currentTime;
        this.markFrameHeartbeat(session, "video currentTime");
      }
      session.fallbackTimer = this.setTimeout(tick, intervalMs);
    };
    session.fallbackTimer = this.setTimeout(tick, intervalMs);
  }
  markFrameHeartbeat(session, source) {
    if (!this.isCurrent(session))
      return;
    session.lastFrameAt = this.now();
    if (this.logFrameHeartbeats || !isHighFrequencyHeartbeat(source))
      this.log(`Video heartbeat: ${source}`);
    this.armFrameWatchdog(session);
    if (isHighFrequencyHeartbeat(source) && (source !== "video currentTime" || this.video.videoWidth > 0 && this.video.readyState >= 2) && (!session.hasVideoFrame || this.statusError)) {
      session.hasVideoFrame = true;
      this.statusError = "";
      this.onStatus("connected", "Connected", "Connected");
    }
  }
  armFrameWatchdog(session) {
    if (!this.isCurrent(session))
      return;
    if (session.frameWatchdogTimer)
      this.clearTimeout(session.frameWatchdogTimer);
    session.frameWatchdogTimer = null;
    if (this.frameTimeoutMs <= 0 || this.paused)
      return;
    session.frameWatchdogTimer = this.setTimeout(() => {
      if (!this.isCurrent(session))
        return;
      const ageMs = this.now() - session.lastFrameAt;
      if (ageMs >= this.frameTimeoutMs) {
        this.log(`No video frame for ${ageMs}ms. Restarting WebRTC.`, "error");
        this.scheduleRestart(session, "video frame timeout");
        return;
      }
      this.armFrameWatchdog(session);
    }, this.frameTimeoutMs);
  }
  scheduleRestart(session, reason, delayMs = this.reconnectDelayMs) {
    if (!this.isCurrent(session) || this.restartTimer)
      return;
    this.log(`Scheduling WebRTC restart in ${delayMs}ms: ${reason}`);
    if (reason === "ICE failed") {
      const hasTurn = this.iceServers.some((server) => (Array.isArray(server.urls) ? server.urls : [server.urls]).some((url) => /^turns?:/i.test(url)));
      this.statusError = hasTurn ? "Connection failed. Check network/TURN." : "Connection failed. Try TURN.";
    } else {
      this.statusError = {
        "ICE disconnected": "Connection lost. Retrying\u2026",
        "signaling closed": "Signaling unavailable. Check server.",
        "video frame timeout": "No video. Retrying\u2026",
        "video track ended": "Video ended. Retrying\u2026"
      }[reason] || "Negotiation failed. Retrying\u2026";
    }
    this.onStatus("reconnecting", "Reconnecting", this.statusError);
    this.closeSession(session, reason);
    this.restartTimer = this.setTimeout(() => {
      this.restartTimer = null;
      this.restartNow(reason);
    }, delayMs);
  }
  restartNow(reason) {
    if (!this.started)
      return;
    this.log(`Restarting WebRTC: ${reason}`);
    this.startNewSession(reason);
  }
  closeCurrentSession(reason) {
    if (this.session)
      this.closeSession(this.session, reason);
  }
  closeSession(session, reason) {
    if (!session || session.closed)
      return;
    session.closed = true;
    session.intentionalClose = true;
    session.frameMetadata.clear();
    this.onVideoFrame(null);
    if (session.frameWatchdogTimer)
      this.clearTimeout(session.frameWatchdogTimer);
    if (session.iceDisconnectTimer)
      this.clearTimeout(session.iceDisconnectTimer);
    if (session.fallbackTimer)
      this.clearTimeout(session.fallbackTimer);
    if (session.loadedDataHandler)
      this.video.removeEventListener("loadeddata", session.loadedDataHandler);
    if (session.frameCallbackHandle && typeof this.video.cancelVideoFrameCallback === "function") {
      this.video.cancelVideoFrameCallback(session.frameCallbackHandle);
    }
    stopTracks(this.video.srcObject);
    this.video.srcObject = null;
    try {
      if (session.pc)
        session.pc.close();
    } catch (err) {
      this.log(`Error closing RTCPeerConnection: ${formatError(err)}`, "error");
    }
    try {
      if (session.ws && (session.ws.readyState === this.openState || session.ws.readyState === this.connectingState)) {
        session.ws.close();
      }
    } catch (err) {
      this.log(`Error closing signaling WebSocket: ${formatError(err)}`, "error");
    }
    if (this.session === session)
      this.session = null;
    this.log(`Closed WebRTC session generation ${session.generation}: ${reason}`);
  }
  resetVideoElement(remoteStream) {
    stopTracks(this.video.srcObject);
    this.video.srcObject = remoteStream;
    this.video.autoplay = true;
    this.video.playsInline = true;
  }
  attachRemoteStream(remoteStream) {
    if (this.video.srcObject !== remoteStream)
      this.video.srcObject = remoteStream;
  }
  startVideoPlayback(session) {
    if (!this.isCurrent(session) || typeof this.video.play !== "function")
      return;
    let playback;
    try {
      playback = this.video.play();
    } catch (err) {
      this.log(`Unable to start video playback: ${formatError(err)}`, "error");
      this.statusError = "Playback failed. Check browser.";
      this.onStatus("disconnected", "Disconnected", this.statusError);
      return;
    }
    if (playback && typeof playback.catch === "function") {
      playback.catch((err) => {
        if (this.isCurrent(session)) {
          this.log(`Unable to start video playback: ${formatError(err)}`, "error");
          this.statusError = "Playback failed. Check browser.";
          this.onStatus("disconnected", "Disconnected", this.statusError);
        }
      });
    }
  }
  cancelRestartTimer() {
    if (!this.restartTimer)
      return;
    this.clearTimeout(this.restartTimer);
    this.restartTimer = null;
  }
  nextReconnectDelay() {
    const delay = this.currentReconnectDelayMs;
    this.currentReconnectDelayMs = Math.min(
      this.currentReconnectDelayMs * this.backoffFactor,
      this.maxReconnectDelayMs
    );
    return delay;
  }
  isCurrent(session) {
    return Boolean(session) && this.session === session && !session.closed && session.generation === this.generation;
  }
  log(message2, type = "info") {
    this.logger(message2, type);
  }
};
function requireConfig(config, key) {
  if (!config || !config[key])
    throw new Error(`Missing WebRTC client config: ${key}`);
  return config[key];
}
function stopTracks(stream) {
  if (!stream || typeof stream.getTracks !== "function")
    return;
  for (const track of stream.getTracks()) {
    if (track && typeof track.stop === "function")
      track.stop();
  }
}
function isHighFrequencyHeartbeat(source) {
  return source === "video frame" || source === "video currentTime";
}
function formatError(err) {
  if (!err)
    return "unknown error";
  return err.message || String(err);
}

// development/web/src/webrtc_config.js
function resolveWebRtcTimingConfig(opkConfig = {}) {
  const webrtcConfig = opkConfig.webrtc || {};
  return {
    frameTimeoutMs: webrtcConfig.frameTimeoutMs ?? opkConfig.webrtcFrameTimeoutMs ?? 3e4,
    reconnectDelayMs: webrtcConfig.reconnectDelayMs ?? 1e3,
    maxReconnectDelayMs: webrtcConfig.maxReconnectDelayMs ?? 15e3,
    backoffFactor: webrtcConfig.backoffFactor ?? 1.1
  };
}
function resolveWebRtcIceConfig(opkConfig = {}) {
  const webrtcConfig = opkConfig.webrtc || {};
  return {
    iceServers: webrtcConfig.iceServers ?? [{ urls: "stun:stun.l.google.com:19302" }]
  };
}

// development/web/src/copy-utils.js?v=icon-copy-buttons-20260608
async function writeClipboard(text3) {
  if (navigator.clipboard?.writeText) {
    try {
      await navigator.clipboard.writeText(text3);
      return;
    } catch {
    }
  }
  const buffer = document.createElement("textarea");
  buffer.value = text3;
  buffer.readOnly = true;
  buffer.style.position = "fixed";
  buffer.style.opacity = "0";
  document.body.appendChild(buffer);
  const activeElement = document.activeElement;
  let copied = false;
  try {
    buffer.focus();
    buffer.select();
    copied = document.execCommand("copy");
  } finally {
    buffer.remove();
    activeElement?.focus?.();
  }
  if (!copied) throw new Error("Clipboard write failed");
}
function setButtonIcon(button2, iconName) {
  const icon2 = button2?.querySelector("[data-icon]");
  if (!icon2)
    return;
  icon2.dataset.icon = iconName;
}
function setButtonFeedback(button2, state2, label) {
  button2.dataset.copyState = state2;
  button2.setAttribute("aria-label", label);
  button2.title = label;
  setButtonIcon(button2, state2 === "copied" ? "check" : "copy");
}
async function copyTextWithFeedback(button2, text3, emptyText = "Empty") {
  if (!button2) return;
  if (!String(text3 || "").trim()) return;
  const originalLabel = button2.getAttribute("aria-label") || button2.title || "Copy";
  if (button2.copyFeedbackTimer) {
    clearTimeout(button2.copyFeedbackTimer);
    button2.copyFeedbackTimer = null;
  }
  button2.dataset.copyState = "copying";
  try {
    await writeClipboard(text3);
    setButtonFeedback(button2, text3 ? "copied" : "empty", text3 ? "Copied" : emptyText);
  } catch (error2) {
    console.debug("Clipboard copy failed", error2);
    setButtonFeedback(button2, "failed", "Copy failed");
  }
  button2.copyFeedbackTimer = setTimeout(() => {
    setButtonFeedback(button2, "idle", originalLabel);
    button2.copyFeedbackTimer = null;
  }, 1500);
}
function setCopyButtonAvailable(button2, available2) {
  if (!button2) return;
  button2.disabled = !available2;
  button2.setAttribute("aria-disabled", available2 ? "false" : "true");
}

// development/web/src/debug-log.js
var copyButton = document.getElementById("copyDebugLogBtn");
var logEl = document.getElementById("log");
var filterRegion = document.getElementById("debugLogFilterRegion");
var filterDisclosure = document.getElementById("toggleDebugLogFilters");
var stageMenu = document.getElementById("logInferenceStage");
var MAX_RUNTIME_ROWS = 1024;
var TAIL_THRESHOLD_PX = 24;
var runtimeRows = [];
var excludedSources = /* @__PURE__ */ new Set();
var excludedSeverities = /* @__PURE__ */ new Set();
var modelStageNames = /* @__PURE__ */ new Map();
var stageLabels = /* @__PURE__ */ new Map();
var selectedStageId = "";
var hasRuntimeFeed = false;
var holdReadingPosition = false;
function isNearTail(log) {
  const height = log.clientHeight;
  return height > 0 && log.scrollHeight - height - log.scrollTop <= TAIL_THRESHOLD_PX;
}
function isFollowingTail(log) {
  return !holdReadingPosition && isNearTail(log);
}
function captureReadingPosition(log) {
  const scrollTop = log.scrollTop;
  const followTail = isFollowingTail(log);
  if (followTail || !log.clientHeight) return { scrollTop, followTail };
  const top = log.getBoundingClientRect().top + log.clientTop;
  for (const row of log.children) {
    if (row.hidden) continue;
    const bounds = row.getBoundingClientRect();
    if (bounds.bottom <= top) continue;
    if (bounds.top >= top + log.clientHeight) break;
    return { scrollTop, followTail, anchor: row, offset: bounds.top - top };
  }
  return { scrollTop, followTail };
}
function restoreReadingPosition(log, { scrollTop, anchor, offset }) {
  let row = anchor;
  if (anchor?.dataset.source === "OPK runtime") {
    const { sequence, timestampMs } = anchor.dataset;
    row = sequence === void 0 ? void 0 : runtimeRows.find((candidate) => candidate.dataset.sequence === sequence && candidate.dataset.timestampMs === timestampMs);
  }
  if (row && !row.hidden) {
    const top = log.getBoundingClientRect().top + log.clientTop;
    log.scrollTop += row.getBoundingClientRect().top - top - offset;
  } else {
    log.scrollTop = scrollTop;
  }
  holdReadingPosition = isNearTail(log);
}
function finishLogUpdate(followTail, hasVisibleRows) {
  if (!hasVisibleRows) return;
  if (followTail) logEl.scrollTop = logEl.scrollHeight;
  if (holdReadingPosition && logEl.clientHeight && !isNearTail(logEl)) holdReadingPosition = false;
}
function applyRowVisibility(row) {
  const { source, severity, stageId } = row.dataset;
  row.hidden = excludedSources.has(source) || excludedSeverities.has(severity) || selectedStageId !== "" && !excludedSources.has("OPK runtime") && stageId !== selectedStageId;
}
function appendLogLine(container, { source, severity, message: message2, timestampMs, stageId, sequence }) {
  const line = document.createElement("div");
  line.className = "log-line";
  line.dataset.source = source;
  line.dataset.severity = severity;
  if (sequence !== void 0) {
    line.dataset.sequence = sequence;
    line.dataset.timestampMs = timestampMs;
  }
  const timestamp = document.createElement("span");
  const time = new Date(timestampMs);
  timestamp.textContent = `[${source === "WebRTC" ? time.toLocaleTimeString() : time.toISOString()}]`;
  const tag = document.createElement("span");
  tag.className = "log-tag";
  const level = document.createElement("span");
  level.className = "log-severity";
  level.textContent = severity === "Warn" ? "Warning" : severity;
  tag.append(source, " \xB7 ", level);
  if (stageId) {
    line.dataset.stageId = stageId;
    const stage = document.createElement("span");
    stage.className = "log-stage";
    stage.textContent = ` \xB7 ${stageLabels.get(stageId) || stageId}`;
    tag.append(stage);
  }
  line.append(timestamp, " ", tag, " ", message2);
  applyRowVisibility(line);
  container.append(line);
  return line;
}
function refreshStages() {
  if (!stageMenu) return;
  const stages = new Map(modelStageNames);
  for (const row of runtimeRows) {
    const { stageId } = row.dataset;
    if (stageId && !stages.has(stageId)) stages.set(stageId, stageId);
  }
  if (selectedStageId && !stages.has(selectedStageId)) stages.set(selectedStageId, selectedStageId);
  const nameCounts = /* @__PURE__ */ new Map();
  for (const name of stages.values()) {
    nameCounts.set(name, (nameCounts.get(name) || 0) + 1);
  }
  const labels = new Map(Array.from(stages, ([id, name]) => [id, nameCounts.get(name) > 1 && name !== id ? `${name} (${id})` : name]));
  const current = Array.from(stageMenu.options).slice(1);
  if (current.length === labels.size && current.every((option) => labels.get(option.value) === option.text)) return;
  stageLabels = labels;
  stageMenu.replaceChildren(
    new Option("All stages", ""),
    ...Array.from(labels, ([id, label]) => new Option(label, id))
  );
  stageMenu.value = selectedStageId;
  for (const row of runtimeRows) {
    const { stageId } = row.dataset;
    if (stageId) row.querySelector(".log-stage").textContent = ` \xB7 ${labels.get(stageId)}`;
  }
}
function setModelStages(event) {
  modelStageNames.clear();
  for (const model of event.detail || []) {
    const id = model.stageId;
    if (typeof id !== "string" || !id) continue;
    const displayName = typeof model.displayName === "string" ? model.displayName.trim() : "";
    const name = typeof model.name === "string" ? model.name.trim() : "";
    modelStageNames.set(id, displayName || name || id);
  }
  refreshStages();
}
function appendWebRtcLog(message2, type = "info") {
  if (logEl) {
    const followTail = isFollowingTail(logEl);
    const severity = type === "error" ? "Error" : "Info";
    const row = appendLogLine(logEl, { source: "WebRTC", severity, message: String(message2), timestampMs: Date.now() });
    finishLogUpdate(followTail, !row.hidden);
    updateCopyButtonState();
  }
  console[type === "error" ? "error" : "log"]("[WebRTC UI]", message2);
}
function readRuntimeRows(records, droppedRecords) {
  const rows = [];
  if (Number.isSafeInteger(droppedRecords) && droppedRecords > 0) {
    const noun = droppedRecords === 1 ? "record" : "records";
    rows.push({
      severity: "Warn",
      message: `Skipped ${droppedRecords} runtime log ${noun}`,
      timestampMs: Date.now()
    });
  }
  for (const record of records.slice(-MAX_RUNTIME_ROWS)) {
    if (!record || typeof record.timestampMs !== "number" || typeof record.message !== "string" || !["Error", "Warn", "Notice", "Info", "Debug"].includes(record.severity)) continue;
    const { severity, timestampMs, message: message2 } = record;
    if (!Number.isFinite(new Date(timestampMs).getTime())) continue;
    const stageId = typeof record.stageId === "string" ? record.stageId : void 0;
    const sequence = typeof record.sequence === "string" ? record.sequence : void 0;
    rows.push({ severity, timestampMs, message: message2, stageId, sequence });
  }
  return rows;
}
function updateRuntimeRows(records, reset, position) {
  const followTail = position?.followTail ?? isFollowingTail(logEl);
  if (reset) {
    for (const row of runtimeRows.splice(0)) row.remove();
  }
  const rows = document.createDocumentFragment();
  for (const record of records) {
    runtimeRows.push(appendLogLine(rows, { ...record, source: "OPK runtime" }));
  }
  for (const row of runtimeRows.splice(0, Math.max(0, runtimeRows.length - MAX_RUNTIME_ROWS))) {
    row.remove();
  }
  const hasVisibleRows = !!rows.querySelector(".log-line:not([hidden])");
  logEl.append(rows);
  refreshStages();
  if (position && !followTail) {
    restoreReadingPosition(logEl, position);
  } else {
    finishLogUpdate(followTail, hasVisibleRows);
  }
  updateCopyButtonState();
}
function createRuntimeLogReceiver() {
  let replacement;
  return ({ reset, records, droppedRecords, replayComplete }) => {
    if (!logEl || !Array.isArray(records)) return;
    if (reset) {
      replacement = hasRuntimeFeed ? [] : void 0;
      hasRuntimeFeed = true;
    }
    const rows = readRuntimeRows(records, droppedRecords);
    if (!replacement) {
      updateRuntimeRows(rows, reset);
      return;
    }
    replacement.splice(0, Math.max(0, replacement.length + rows.length - MAX_RUNTIME_ROWS));
    replacement.push(...rows.slice(-MAX_RUNTIME_ROWS));
    if (replayComplete === true) {
      updateRuntimeRows(replacement, true, captureReadingPosition(logEl));
      replacement = void 0;
    }
  };
}
async function copyLog() {
  const visible = logEl?.querySelectorAll(".log-line:not([hidden])") || [];
  const text3 = Array.from(visible, (line) => line.textContent.trim()).join("\n");
  await copyTextWithFeedback(copyButton, text3, "Copy");
}
function updateCopyButtonState() {
  setCopyButtonAvailable(copyButton, !!logEl?.querySelector(".log-line:not([hidden])"));
}
function applyFilters() {
  for (const row of logEl?.children || []) applyRowVisibility(row);
  updateCopyButtonState();
}
function bindFilterGroup(buttons, valueKey, exclusions, lastActiveHint) {
  for (const button2 of buttons) {
    button2.addEventListener("click", () => {
      if (button2.getAttribute("aria-disabled") === "true") return;
      const value = button2.dataset[valueKey];
      if (!exclusions.delete(value)) exclusions.add(value);
      for (const option of buttons) {
        const included = !exclusions.has(option.dataset[valueKey]);
        const lastActive = included && buttons.length - exclusions.size === 1;
        option.setAttribute("aria-pressed", String(included));
        option.setAttribute("aria-disabled", String(lastActive));
        option.title = lastActive ? lastActiveHint : `${included ? "Hide" : "Show"} ${option.textContent} logs`;
      }
      stageMenu.disabled = excludedSources.has("OPK runtime");
      applyFilters();
    });
  }
}
bindFilterGroup(
  document.querySelectorAll("[data-log-severity]"),
  "logSeverity",
  excludedSeverities,
  "Keep at least one severity on"
);
bindFilterGroup(
  document.querySelectorAll("[data-log-source]"),
  "logSource",
  excludedSources,
  "Keep at least one log source on"
);
stageMenu?.addEventListener("change", () => {
  selectedStageId = stageMenu.value;
  refreshStages();
  applyFilters();
});
filterDisclosure?.addEventListener("click", () => {
  filterRegion.inert = !filterRegion.inert;
  const visible = !filterRegion.inert;
  filterDisclosure.setAttribute("aria-expanded", String(visible));
  filterDisclosure.setAttribute("aria-pressed", String(visible));
  filterDisclosure.title = visible ? "Hide filters" : "Show filters";
});
window.addEventListener("models-change", setModelStages);
var releaseReadingPosition = () => {
  holdReadingPosition = false;
};
logEl?.addEventListener("wheel", releaseReadingPosition, { passive: true });
logEl?.addEventListener("touchmove", releaseReadingPosition, { passive: true });
logEl?.addEventListener("keydown", (event) => {
  if (["ArrowDown", "ArrowUp", "PageDown", "PageUp", "Home", "End", " "].includes(event.key)) {
    releaseReadingPosition();
  }
});
logEl?.addEventListener("scroll", () => {
  if (holdReadingPosition && logEl.clientHeight && !isNearTail(logEl)) releaseReadingPosition();
});
copyButton?.addEventListener("click", copyLog);
updateCopyButtonState();

// development/web/src/webrtc.js
var video = document.getElementById("video");
var statusPill = document.getElementById("status-pill");
var statusLabelEl = document.getElementById("status-label");
var statusSubtextEl = document.getElementById("status-subtext");
var statusLineEl = document.getElementById("status-line");
var overlay = document.getElementById("video-overlay");
var overlayText = document.getElementById("overlay-text");
function setStatus(state2, label, subtext) {
  if (statusPill) {
    statusPill.classList.remove("connecting", "connected", "reconnecting", "disconnected", "stopped");
    statusPill.classList.add(state2);
  }
  statusLineEl.classList.remove("connecting", "connected", "reconnecting", "disconnected", "stopped");
  statusLineEl.classList.add(state2);
  if (statusLabelEl)
    statusLabelEl.textContent = label.toUpperCase();
  if (subtext && statusSubtextEl)
    statusSubtextEl.textContent = subtext;
  setStatusLine(subtext || label);
  switch (state2) {
    case "connecting":
    case "reconnecting":
    case "disconnected":
      overlay.classList.remove("hidden");
      overlayText.textContent = subtext || label;
      break;
    case "connected":
    case "stopped":
      overlay.classList.add("hidden");
      break;
  }
}
function setStatusLine(text3) {
  console.log("setStatusLine: " + text3);
  const textEl = statusLineEl.querySelector(".status-line-text");
  if (textEl) {
    textEl.textContent = text3;
  } else {
    statusLineEl.textContent = text3;
  }
}
var WS_PROTO = location.protocol === "https:" ? "wss" : "ws";
var WS_HOST = location.hostname;
var WS_PORT = window.OPK_CONFIG && window.OPK_CONFIG.wsPort || (location.port || (location.protocol === "https:" ? 443 : 80));
var SIGNALING_URL = `${WS_PROTO}://${WS_HOST}:${WS_PORT}/ws`;
var WEBRTC_TIMING_CONFIG = resolveWebRtcTimingConfig(window.OPK_CONFIG || {});
var WEBRTC_ICE_CONFIG = resolveWebRtcIceConfig(window.OPK_CONFIG || {});
var client = createWebRtcClient({
  video,
  signalingUrl: SIGNALING_URL,
  ...WEBRTC_TIMING_CONFIG,
  ...WEBRTC_ICE_CONFIG,
  logger: appendWebRtcLog,
  onStatus: setStatus,
  onVideoFrame: (message2) => {
    window.dispatchEvent(new CustomEvent("video-frame-metadata", { detail: message2 }));
  },
  onRemoteTrack: (track) => {
    if (track.kind === "audio")
      appendWebRtcLog("Audio track attached. If muted=false, you should hear sound.");
  },
  WebSocketFactory: (url) => new WebSocket(url),
  RTCPeerConnectionFactory: (options) => new RTCPeerConnection(options),
  MediaStreamFactory: () => new MediaStream(),
  RTCSessionDescriptionFactory: (description) => new RTCSessionDescription(description),
  RTCIceCandidateFactory: (candidate) => new RTCIceCandidate(candidate),
  webSocketOpenState: WebSocket.OPEN,
  webSocketConnectingState: WebSocket.CONNECTING
});
window.addEventListener("feed-pause-change", (event) => {
  client.setPaused(event.detail?.paused);
});
window.addEventListener("pipeline-state-change", (event) => {
  const state2 = event.detail;
  if (!state2 || state2.pending) return;
  if (state2.state === "READY") {
    client.stop();
    setStatus("stopped", "WebRTC stopped");
  } else if (state2.state === "PLAYING" || state2.state === "PAUSED") client.start();
});
client.start();

// development/web/src/video-controls.js
var playBtn = document.getElementById("playPauseBtn");
var playIcon = document.getElementById("playPauseIcon");
var playText = playBtn ? playBtn.querySelector(".video-control-text") : null;
var stopBtn = document.getElementById("stopPipelineBtn");
var pipelineStatus = document.getElementById("pipelineStatus");
var pipelineError = document.getElementById("pipelineError");
var video2 = document.getElementById("video");
var isPipelinePlaying = false;
var currentPipelineState = null;
var setBusy = (busy) => {
  if (!playBtn) return;
  const unavailable = busy || !currentPipelineState;
  playBtn.disabled = unavailable;
  if (stopBtn) stopBtn.disabled = unavailable || currentPipelineState.state === "READY";
  playBtn.setAttribute("aria-busy", String(busy));
};
var renderPlayPause = () => {
  if (!playBtn || !playIcon || !playText) return;
  const isPaused = !isPipelinePlaying;
  document.body.classList.toggle("is-feed-paused", isPaused);
  if (currentPipelineState) document.body.classList.toggle("is-feed-stopped", ["READY", "NULL"].includes(currentPipelineState.state));
  playIcon.dataset.icon = isPaused ? "play" : "pause";
  const action = isPaused ? "Play" : "Pause";
  playText.textContent = action;
  playBtn.setAttribute("aria-label", `${action} pipeline`);
  playBtn.title = `${action} pipeline`;
  setBusy(Boolean(currentPipelineState?.busy || currentPipelineState?.pending));
};
var dispatchPauseState = () => {
  window.dispatchEvent(new CustomEvent("feed-pause-change", {
    detail: { paused: Boolean(window.OPK_FEED_PAUSED) }
  }));
};
var freezeFeedFrame = () => {
  if (!video2) return;
  const wrapper = video2.closest(".video-wrapper");
  if (!wrapper) return;
  let canvas3 = document.getElementById("videoFreezeFrame");
  if (!canvas3) {
    canvas3 = document.createElement("canvas");
    canvas3.id = "videoFreezeFrame";
    canvas3.className = "video-freeze-frame";
    canvas3.setAttribute("aria-hidden", "true");
    wrapper.appendChild(canvas3);
  }
  const width = video2.videoWidth || Math.max(1, Math.round(video2.clientWidth || wrapper.clientWidth || 1280));
  const height = video2.videoHeight || Math.max(1, Math.round(video2.clientHeight || wrapper.clientHeight || 720));
  canvas3.width = width;
  canvas3.height = height;
  try {
    const context = canvas3.getContext("2d");
    context?.drawImage(video2, 0, 0, width, height);
  } catch (error2) {
    console.warn("Video freeze frame failed", error2);
  }
  canvas3.classList.add("is-visible");
};
var resumeFeedFrame = async () => {
  const canvas3 = document.getElementById("videoFreezeFrame");
  canvas3?.classList.remove("is-visible");
  try {
    if (video2?.paused) {
      await video2.play();
    }
  } catch (error2) {
    console.warn("Video resume failed", error2);
  }
};
var setPipelineState = (state2) => {
  const previousState = currentPipelineState;
  currentPipelineState = state2;
  const isChanging = Boolean(state2?.busy || state2?.pending);
  const labels = { PLAYING: "Running", PAUSED: "Paused", READY: "Stopped" };
  if (pipelineStatus) pipelineStatus.textContent = !state2 ? "Disconnected" : isChanging ? "Changing\u2026" : state2.error ? "Error" : labels[state2.state] || state2.state;
  if (pipelineError) {
    pipelineError.textContent = state2?.error || "";
    pipelineError.hidden = !state2?.error;
  }
  if (!state2) {
    renderPlayPause();
    return;
  }
  const wasPlaying = isPipelinePlaying;
  isPipelinePlaying = Boolean(state2?.playing);
  window.OPK_FEED_PAUSED = !isPipelinePlaying;
  const pauseStateNeedsSync = !previousState || wasPlaying !== isPipelinePlaying || previousState.state !== state2.state;
  if (pauseStateNeedsSync) {
    if (isPipelinePlaying || state2.state === "PAUSED") void resumeFeedFrame();
    else freezeFeedFrame();
    dispatchPauseState();
  }
  if (state2?.state === "READY" && previousState?.state !== "READY") {
    window.dispatchEvent(new CustomEvent("pipeline-stopped"));
  }
  renderPlayPause();
};
var requestState = (state2) => {
  setBusy(true);
  try {
    ctrlSend({ type: "change_pipeline_state", state: state2 });
  } catch (error2) {
    setPipelineState(null);
  }
};
var requestPlayPause = (event) => {
  event?.preventDefault();
  requestState(isPipelinePlaying ? "PAUSED" : "PLAYING");
};
stopBtn?.addEventListener("click", () => requestState("READY"));
playBtn?.addEventListener("click", requestPlayPause);
renderPlayPause();

// development/web/src/audio.js
var video3 = document.getElementById("video");
var muteBtn = document.getElementById("muteUnmuteBtn");
var muteIcon = document.getElementById("muteUnmuteIcon");
var muteText = muteBtn.querySelector(".video-control-text");
muteBtn.addEventListener("click", () => {
  video3.muted = !video3.muted;
  updateAudioButton();
});
function updateAudioButton() {
  const action = video3.muted ? "Unmute Audio" : "Mute Audio";
  muteIcon.dataset.icon = video3.muted ? "volume-x" : "volume-2";
  muteText.textContent = action;
  muteBtn.setAttribute("aria-label", action);
  muteBtn.title = action;
}
video3.addEventListener("volumechange", updateAudioButton);
updateAudioButton();
function enableAudioButton(enable) {
  if (muteBtn) {
    muteBtn.hidden = !enable;
  }
}

// development/web/src/microphone_client.js
var MicrophoneClient = class {
  constructor({
    getUserMedia,
    createPeer,
    createSocket,
    signalingUrl: signalingUrl2,
    iceServers,
    onStatus = () => {
    },
    timeoutMs = 15e3
  }) {
    Object.assign(this, {
      getUserMedia,
      createPeer,
      createSocket,
      signalingUrl: signalingUrl2,
      iceServers,
      onStatus,
      timeoutMs
    });
    this.session = null;
    this.devices = /* @__PURE__ */ new Map();
  }
  stop(message2 = "Microphone off") {
    for (const kind of [...this.devices.keys()])
      this.release(kind, message2);
    const session = this.session;
    this.session = null;
    if (session) {
      clearTimeout(session.timer);
      session.pc?.close();
      session.ws?.close();
    }
  }
  release(kind, message2) {
    const device = this.devices.get(kind);
    if (!device) return;
    this.devices.delete(kind);
    device.stream?.getTracks().forEach((track) => track.stop());
    if (device.transceiver) {
      const session = this.session;
      session.mediaChanges = session.mediaChanges.then(() => {
        if (this.session !== session) return;
        session.pc.removeTrack(device.transceiver.sender);
        device.transceiver.direction = "sendonly";
      });
    }
    this.onStatus(false, message2, kind);
  }
  stopTrack(kind, message2 = `${kind === "audio" ? "Microphone" : "Camera"} off`) {
    const attached = Boolean(this.devices.get(kind)?.transceiver);
    this.release(kind, message2);
    if (!this.devices.size) this.stop();
    else if (attached) this.session?.negotiate();
  }
  async start(kind = "audio") {
    if (!["audio", "video"].includes(kind)) throw new Error("Invalid capture kind");
    if (this.devices.has(kind))
      return;
    const label = kind === "audio" ? "Microphone" : "Camera";
    const device = {};
    this.devices.set(kind, device);
    this.onStatus(true, `Waiting for ${label.toLowerCase()} permission\u2026`, kind);
    try {
      const stream = await this.getUserMedia({
        audio: kind === "audio" ? { echoCancellation: true } : false,
        video: kind === "video"
      });
      if (this.devices.get(kind) !== device) {
        stream.getTracks().forEach((track2) => track2.stop());
        return;
      }
      device.stream = stream;
      const track = stream.getTracks().find((track2) => track2.kind === kind);
      if (!track) throw new Error(`No ${label.toLowerCase()} track`);
      if (!this.session) this.connect();
      const session = this.session;
      device.transceiver = session.transceivers.get(kind);
      if (device.transceiver) {
        const change = session.mediaChanges.then(async () => {
          if (this.session !== session || this.devices.get(kind) !== device) return;
          await device.transceiver.sender.replaceTrack(track);
          device.transceiver.sender.setStreams(stream);
        });
        session.mediaChanges = change.catch(() => {
        });
        await change;
        if (this.session !== session || this.devices.get(kind) !== device) return;
      } else {
        device.transceiver = session.pc.addTransceiver(track, { direction: "sendonly", streams: [stream] });
        session.transceivers.set(kind, device.transceiver);
      }
      track.onended = () => {
        if (this.devices.get(kind) === device)
          this.stopTrack(kind, `${label} disconnected`);
      };
      this.onStatus(true, `Connecting ${label.toLowerCase()}\u2026`, kind);
      this.session.negotiate();
    } catch (error2) {
      if (this.devices.get(kind) === device)
        this.stopTrack(kind, `${label}: ${error2.message || String(error2)}`);
    }
  }
  connect() {
    const session = {
      localIce: [],
      remoteIce: [],
      offered: false,
      messages: Promise.resolve(),
      mediaChanges: Promise.resolve(),
      transceivers: /* @__PURE__ */ new Map()
    };
    this.session = session;
    const current = () => this.session === session;
    const fail = (error2) => {
      if (current())
        this.stop("Capture: " + (error2.message || String(error2)));
    };
    try {
      const pc = session.pc = this.createPeer({ iceServers: this.iceServers });
      const ws = session.ws = this.createSocket(this.signalingUrl);
      session.timer = setTimeout(() => fail(new Error("Connection timed out")), this.timeoutMs);
      const send = (message2) => ws.send(JSON.stringify(message2));
      pc.onicecandidate = (event) => {
        if (!current() || !event.candidate)
          return;
        const message2 = { type: "candidate", ice: event.candidate };
        try {
          if (session.offered)
            send(message2);
          else
            session.localIce.push(message2);
        } catch (error2) {
          fail(error2);
        }
      };
      pc.onconnectionstatechange = () => {
        if (!current())
          return;
        if (pc.connectionState === "connected") {
          if (!session.negotiating) clearTimeout(session.timer);
          for (const [kind, device] of this.devices) {
            if (device.transceiver)
              this.onStatus(true, `${kind === "audio" ? "Microphone" : "Camera"} sharing`, kind);
          }
        } else if (["failed", "closed", "disconnected"].includes(pc.connectionState)) {
          fail(new Error("Connection lost"));
        }
      };
      session.negotiate = async () => {
        session.dirty = true;
        if (!session.open || session.negotiating || !current()) return;
        session.negotiating = true;
        session.dirty = false;
        session.offered = false;
        clearTimeout(session.timer);
        session.timer = setTimeout(() => fail(new Error("Negotiation timed out")), this.timeoutMs);
        try {
          await session.mediaChanges;
          if (!current())
            return;
          const capture = Object.fromEntries(["audio", "video"].map((kind) => [kind, Boolean(this.devices.get(kind)?.transceiver)]));
          const offer = await pc.createOffer();
          if (!current())
            return;
          await pc.setLocalDescription(offer);
          if (!current())
            return;
          send({ type: "offer", sdp: pc.localDescription.sdp, capture });
          session.offered = true;
          for (const message2 of session.localIce)
            send(message2);
          session.localIce = [];
        } catch (error2) {
          fail(error2);
        }
      };
      ws.onopen = () => {
        session.open = true;
        return session.negotiate();
      };
      ws.onmessage = (event) => {
        session.messages = session.messages.then(async () => {
          if (!current())
            return;
          const message2 = JSON.parse(event.data);
          if (message2.type === "answer" && typeof message2.sdp === "string") {
            if (!session.negotiating || !session.offered)
              throw new Error("Unexpected answer");
            await pc.setRemoteDescription({ type: "answer", sdp: message2.sdp });
            if (!current()) return;
            for (const candidate of session.remoteIce) {
              if (!current())
                return;
              await pc.addIceCandidate(candidate);
            }
            session.remoteIce = [];
            session.negotiating = false;
            if (pc.connectionState === "connected") {
              clearTimeout(session.timer);
              for (const [kind, device] of this.devices) {
                if (device.transceiver)
                  this.onStatus(true, `${kind === "audio" ? "Microphone" : "Camera"} sharing`, kind);
              }
            }
            if (session.dirty) await session.negotiate();
          } else if (message2.type === "candidate" && message2.ice) {
            if (pc.remoteDescription)
              await pc.addIceCandidate(message2.ice);
            else
              session.remoteIce.push(message2.ice);
          } else {
            throw new Error("Invalid signaling response");
          }
        }).catch(fail);
      };
      ws.onerror = () => fail(new Error("Signaling unavailable"));
      ws.onclose = () => fail(new Error("Signaling disconnected"));
    } catch (error2) {
      fail(error2);
    }
  }
};

// development/web/src/microphone.js
var button = document.getElementById("microphoneBtn");
var icon = document.getElementById("microphoneIcon");
var status = document.getElementById("microphoneStatus");
var cameraButton = document.getElementById("cameraBtn");
var cameraIcon = document.getElementById("cameraIcon");
var cameraStatus = document.getElementById("cameraStatus");
var microphoneAvailable = false;
var microphoneConfig = window.OPK_CONFIG || {};
var signalingUrl = new URL(location.href);
signalingUrl.protocol = location.protocol === "https:" ? "wss:" : "ws:";
signalingUrl.port = String(microphoneConfig.micWsPort ?? 8003);
signalingUrl.pathname = "/ws";
signalingUrl.search = "";
signalingUrl.hash = "";
var client2 = new MicrophoneClient({
  getUserMedia: (constraints) => navigator.mediaDevices.getUserMedia(constraints),
  createPeer: (options) => new RTCPeerConnection(options),
  createSocket: (url) => new WebSocket(url),
  signalingUrl: signalingUrl.href,
  ...resolveWebRtcIceConfig(microphoneConfig),
  onStatus: (active, message2, kind) => {
    if (kind === "audio")
      window.dispatchEvent(new CustomEvent("microphone-state", { detail: { active } }));
    const control = kind === "video" ? cameraButton : button;
    const indicator = kind === "video" ? cameraIcon : icon;
    const output = kind === "video" ? cameraStatus : status;
    const name = kind === "video" ? "camera" : "microphone";
    const glyph = kind === "video" ? "video" : "mic";
    const action = kind === "video" ? active ? `Stop sharing ${name}` : `Share ${name}` : active ? "Mute Mic" : "Unmute Mic";
    control.setAttribute("aria-pressed", String(active));
    control.setAttribute("aria-label", action);
    if (kind === "audio") control.querySelector(".video-control-text").textContent = action;
    control.title = action;
    indicator.dataset.icon = active ? glyph : `${glyph}-off`;
    output.textContent = ["Microphone off", "Camera off", "Microphone sharing", "Camera sharing"].includes(message2) ? "" : message2;
    output.hidden = !microphoneAvailable || !output.textContent;
  }
});
function enableMicrophoneButton(enable) {
  microphoneAvailable = enable === true;
  button.style.display = microphoneAvailable ? "inline-flex" : "none";
  button.disabled = !microphoneAvailable;
  status.hidden = !microphoneAvailable || !status.textContent;
  cameraButton.style.display = microphoneAvailable ? "inline-flex" : "none";
  cameraButton.disabled = !microphoneAvailable;
  cameraStatus.hidden = !microphoneAvailable || !cameraStatus.textContent;
  if (!microphoneAvailable)
    client2.stop();
}
button.addEventListener("click", () => {
  if (!microphoneAvailable)
    return;
  if (client2.devices.has("audio")) {
    client2.stopTrack("audio");
  } else if (!navigator.mediaDevices?.getUserMedia) {
    status.textContent = "Microphone unavailable. Open this page through localhost.";
    status.hidden = false;
  } else {
    void client2.start();
  }
});
cameraButton.addEventListener("click", () => {
  if (!microphoneAvailable) return;
  if (client2.devices.has("video")) {
    client2.stopTrack("video");
  } else if (!navigator.mediaDevices?.getUserMedia) {
    cameraStatus.textContent = "Camera unavailable. Open this page through localhost.";
    cameraStatus.hidden = false;
  } else {
    void client2.start("video");
  }
});
window.addEventListener("pagehide", () => client2.stop());

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification-kind.js
var ClassificationKind;
(function(ClassificationKind2) {
  ClassificationKind2[ClassificationKind2["Unspecified"] = 0] = "Unspecified";
  ClassificationKind2[ClassificationKind2["Categorical"] = 1] = "Categorical";
  ClassificationKind2[ClassificationKind2["RecognizedText"] = 2] = "RecognizedText";
})(ClassificationKind || (ClassificationKind = {}));

// development/web/src/classification-results.js
var validProbability = (value) => typeof value === "number" && Number.isFinite(value) && value >= 0 && value <= 1;
var validClassificationContext = (value) => value.subjectUuid == null || value.subject?.valid === true;
var validEmptyClassification = (value) => validClassificationContext(value) && (value.kind === ClassificationKind.Categorical && Boolean(value.labelSet) || value.kind === ClassificationKind.RecognizedText && !value.labelSet);
function validCandidate(classification, candidate) {
  if (!candidate || candidate.confidence != null && !validProbability(candidate.confidence)) return false;
  if (classification.kind === ClassificationKind.Categorical)
    return Boolean(classification.labelSet) && Number.isInteger(candidate.classId) && candidate.classId >= 0;
  if (classification.kind === ClassificationKind.RecognizedText)
    return !classification.labelSet && candidate.classId == null;
  return false;
}
function presenceOutcome(data) {
  if (!data || !validClassificationContext(data)) return null;
  const result = data?.result;
  if (!result || typeof result.personPresent !== "boolean") return null;
  if (result.yesScore == null && result.noScore == null) return result.personPresent;
  return Number.isFinite(result.yesScore) && Number.isFinite(result.noScore) ? result.personPresent : null;
}
function contactOutcome(data) {
  const result = data?.result;
  if (!result || typeof result.inContact !== "boolean" || result.confidence != null && !validProbability(result.confidence)) return null;
  return result.inContact;
}

// development/web/src/gaze-results.js
function validGaze(data) {
  return Boolean(data?.angles) && Number.isFinite(data.angles.yawDegrees) && Number.isFinite(data.angles.pitchDegrees) && (data.confidence == null || validProbability(data.confidence));
}
function wrapDegrees(value) {
  const angle = value % 360;
  return angle > 180 ? angle - 360 : angle < -180 ? angle + 360 : angle;
}

// development/web/src/overlay-drawing.js
function createCoordinateMapper({ canvasWidth, canvasHeight, videoWidth, videoHeight, perception }) {
  const frame = findVideoFrame(perception);
  const sourceWidth = positiveNumber(frame?.originalWidth) || positiveNumber(videoWidth) || canvasWidth;
  const sourceHeight = positiveNumber(frame?.originalHeight) || positiveNumber(videoHeight) || canvasHeight;
  const display = calculateContainedRect(canvasWidth, canvasHeight, positiveNumber(videoWidth) || sourceWidth, positiveNumber(videoHeight) || sourceHeight);
  const scaleX = display.width / sourceWidth;
  const scaleY = display.height / sourceHeight;
  return {
    sourceWidth,
    sourceHeight,
    display,
    point(x, y, basis) {
      return {
        x: display.x + Number(x || 0) * (positiveNumber(basis?.frameWidth) ? display.width / basis.frameWidth : scaleX),
        y: display.y + Number(y || 0) * (positiveNumber(basis?.frameHeight) ? display.height / basis.frameHeight : scaleY)
      };
    },
    lengthX(value) {
      return Number(value || 0) * scaleX;
    },
    lengthY(value) {
      return Number(value || 0) * scaleY;
    },
    rect(rect) {
      if (rect.spatialValid === false) return null;
      const origin = this.point(rect.x, rect.y, rect);
      return {
        x: origin.x,
        y: origin.y,
        width: positiveNumber(rect.frameWidth) ? rect.width * display.width / rect.frameWidth : this.lengthX(rect.width ?? rect.w),
        height: positiveNumber(rect.frameHeight) ? rect.height * display.height / rect.frameHeight : this.lengthY(rect.height ?? rect.h)
      };
    }
  };
}
function calculateContainedRect(canvasWidth, canvasHeight, videoWidth, videoHeight) {
  if (!positiveNumber(videoWidth) || !positiveNumber(videoHeight)) {
    return { x: 0, y: 0, width: canvasWidth, height: canvasHeight };
  }
  const canvasRatio = canvasWidth / canvasHeight;
  const videoRatio = videoWidth / videoHeight;
  if (canvasRatio > videoRatio) {
    const height2 = canvasHeight;
    const width2 = height2 * videoRatio;
    return { x: (canvasWidth - width2) / 2, y: 0, width: width2, height: height2 };
  }
  const width = canvasWidth;
  const height = width / videoRatio;
  return { x: 0, y: (canvasHeight - height) / 2, width, height };
}
function findVideoFrame(perception) {
  for (const layer2 of perception?.layers || []) {
    for (const detection of layer2.detections || []) {
      if (detection?.type === "VideoFrame" && detection.data) {
        return detection.data;
      }
    }
  }
  return null;
}
function drawObjectBox(ctx, rect, mapper, color) {
  const box = mapper.rect(rect);
  if (!box || box.width <= 0 || box.height <= 0) {
    return;
  }
  ctx.save();
  ctx.strokeStyle = color;
  ctx.lineWidth = 2;
  ctx.strokeRect(box.x, box.y, box.width, box.height);
  const description = rect.displayText || rect.label || rect.text || confidenceLabel(rect.confidence);
  const label = rect.excluded ? ["Excluded", description].filter(Boolean).join(" \xB7 ") : description;
  if (label) {
    drawTextChip(ctx, label, box.x, Math.max(2, box.y - 22), 13, color);
  }
  ctx.restore();
}
function drawFace(ctx, rect, mapper, color) {
  const box = mapper.rect(rect);
  if (!box) return;
  const cx = box.x + box.width / 2;
  const cy = box.y + box.height / 2;
  const radius = Math.abs(box.width) / 2;
  ctx.save();
  ctx.strokeStyle = color;
  ctx.lineWidth = 2;
  ctx.beginPath();
  ctx.arc(cx, cy, radius, 0, Math.PI * 2);
  ctx.stroke();
  ctx.restore();
}
function drawClassification(ctx, classification, display, color, heading, alignRight = false, bottomOffset = 0) {
  const candidates = Array.isArray(classification?.candidates) ? classification.candidates : [];
  if (candidates.length === 0) {
    return 0;
  }
  const fontSize = 14;
  const lineHeight = fontSize * 1.5;
  const padding = 10;
  const startY = display.y + display.height - bottomOffset - candidates.length * lineHeight - 2 * padding;
  const textX = classificationTextX(display, padding, alignRight);
  if (heading) {
    drawTextChip(
      ctx,
      heading,
      textX,
      Math.max(display.y + padding, startY - lineHeight),
      fontSize,
      color,
      alignRight
    );
  }
  candidates.forEach((candidate, index) => {
    if (!validCandidate(classification, candidate)) return;
    const score = candidate.confidence == null ? "" : ` (${(candidate.confidence * 100).toFixed(1)}%)`;
    const text3 = `#${index + 1}: ${candidate.text || (candidate.classId ?? "")}${score}`;
    drawTextChip(
      ctx,
      text3,
      textX,
      startY + index * lineHeight,
      fontSize,
      color,
      alignRight
    );
  });
  return classificationPanelHeight(candidates.length, heading);
}
function classificationHeading(layer2) {
  return layer2?.producer?.implementation || "";
}
function classificationTextX(display, padding, alignRight) {
  if (!alignRight) {
    return display.x + padding;
  }
  return display.x + display.width - padding;
}
function classificationPanelHeight(candidateCount, heading) {
  const fontSize = 14;
  const lineHeight = fontSize * 1.5;
  const padding = 10;
  return candidateCount * lineHeight + (heading ? lineHeight : 0) + 2 * padding;
}
function drawPersonClassification(ctx, personClassification, display, now, color, fullDisplay) {
  const isPerson = presenceOutcome(personClassification);
  if (!display || display.width <= 0 || display.height <= 0 || now % 1e3 >= 800 || isPerson === null) {
    return;
  }
  const label = isPerson ? "PERSON" : "NON-PERSON";
  const fontSize = Math.max(28, Math.min(64, display.width / 12));
  ctx.save();
  ctx.beginPath();
  ctx.rect(display.x, display.y, display.width, display.height);
  ctx.clip();
  if (display.x !== fullDisplay.x || display.y !== fullDisplay.y || display.width !== fullDisplay.width || display.height !== fullDisplay.height) {
    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.strokeRect(display.x, display.y, display.width, display.height);
  }
  ctx.font = `700 ${fontSize}px monospace`;
  const metrics = ctx.measureText(label);
  const fittedSize = Math.min(fontSize, fontSize * (display.width - 8) / metrics.width, display.height - 4);
  if (fittedSize >= 1) {
    ctx.font = `${fittedSize}px monospace`;
    const x = display.x + (display.width - ctx.measureText(label).width - 8) / 2;
    const y = display.y + (display.height - fittedSize - 4) / 2;
    drawTextChip(ctx, label, x, y, fittedSize, color);
  }
  ctx.restore();
}
function drawTrackTrace(ctx, trace, mapper, color) {
  const points = Array.isArray(trace?.points) ? trace.points : [];
  if (trace.trackingValid !== true || trace.spatialValid === false || points.length < 2) {
    return;
  }
  const segments = points.length - 1;
  for (let i = 0; i < segments; i += 1) {
    if (!points[i] || !points[i + 1]) continue;
    const from = mapper.point(points[i].x, points[i].y, trace);
    const to = mapper.point(points[i + 1].x, points[i + 1].y, trace);
    const alpha = 0.35 + 0.65 * ((i + 1) / segments);
    drawArrow(ctx, from, to, hexToRgba(color, alpha), 4, 0);
  }
}
function drawGazeVector(ctx, gaze, parent, mapper, color) {
  if (!validGaze(gaze)) return;
  const yawDegrees = wrapDegrees(gaze.angles.yawDegrees);
  const pitchDegrees = wrapDegrees(gaze.angles.pitchDegrees);
  if (nearZero(yawDegrees) && nearZero(pitchDegrees)) return;
  const parentBox = mapper.rect(parent);
  if (!parentBox) return;
  const start = { x: parentBox.x + parentBox.width / 2, y: parentBox.y + parentBox.height / 2 };
  drawArrow(ctx, start, gazeEndpoint(start, yawDegrees, pitchDegrees, 120), color, 3, 10);
}
function drawCameraContactMarker(ctx, classification, face, mapper, color) {
  const hasContact = contactOutcome(classification);
  if (hasContact === null || !face) {
    return;
  }
  const box = mapper.rect(face);
  if (!box) return;
  const cx = box.x + box.width / 2;
  const cy = box.y + box.height / 2;
  const radiusBase = Math.min(Math.abs(box.width), Math.abs(box.height)) * 0.5;
  const radius = hasContact ? clamp(radiusBase * 0.65, 18, 80) : clamp(radiusBase * 1.15, 28, 140);
  ctx.save();
  ctx.strokeStyle = color;
  ctx.fillStyle = color;
  ctx.lineWidth = hasContact ? 5 : 8;
  ctx.setLineDash(hasContact ? [] : [6, 4]);
  ctx.beginPath();
  ctx.arc(cx, cy, radius, 0, Math.PI * 2);
  ctx.stroke();
  ctx.beginPath();
  ctx.arc(cx, cy, hasContact ? 5 : 7, 0, Math.PI * 2);
  ctx.fill();
  ctx.restore();
}
function drawTextChip(ctx, text3, x, y, fontSize, color = "#ffffff", alignRight = false) {
  ctx.save();
  ctx.font = `${fontSize}px monospace`;
  ctx.textBaseline = "top";
  const paddingX = 4;
  const paddingY = 2;
  const metrics = ctx.measureText(text3);
  const width = metrics.width + paddingX * 2;
  const height = fontSize + paddingY * 2;
  const drawX = alignRight ? x - width : x;
  ctx.fillStyle = "rgba(0, 0, 0, 0.78)";
  ctx.fillRect(drawX, y, width, height);
  ctx.fillStyle = color;
  ctx.fillText(text3, drawX + paddingX, y + paddingY);
  ctx.restore();
}
function drawArrow(ctx, from, to, color, width = 3, headSize = 10) {
  ctx.save();
  ctx.strokeStyle = color;
  ctx.fillStyle = color;
  ctx.lineWidth = width;
  ctx.lineCap = "round";
  ctx.beginPath();
  ctx.moveTo(from.x, from.y);
  ctx.lineTo(to.x, to.y);
  ctx.stroke();
  if (headSize > 0) {
    const angle = Math.atan2(to.y - from.y, to.x - from.x);
    ctx.beginPath();
    ctx.moveTo(to.x, to.y);
    ctx.lineTo(to.x - headSize * Math.cos(angle - Math.PI / 6), to.y - headSize * Math.sin(angle - Math.PI / 6));
    ctx.lineTo(to.x - headSize * Math.cos(angle + Math.PI / 6), to.y - headSize * Math.sin(angle + Math.PI / 6));
    ctx.closePath();
    ctx.fill();
  }
  ctx.restore();
}
function gazeEndpoint(start, yawDeg, pitchDeg, lengthPx) {
  const yaw = wrapDegrees(yawDeg) * Math.PI / 180;
  const pitch = wrapDegrees(pitchDeg) * Math.PI / 180;
  return {
    x: start.x - Math.sin(yaw) * Math.cos(pitch) * lengthPx,
    y: start.y - Math.sin(pitch) * lengthPx
  };
}
function confidenceLabel(confidence) {
  return Number.isFinite(confidence) ? `${(confidence * 100).toFixed(1)}%` : "";
}
function positiveNumber(value) {
  return Number.isFinite(Number(value)) && Number(value) > 0 ? Number(value) : 0;
}
function nearZero(value) {
  return Number(value) < 0.1 && Number(value) > -0.1;
}
function clamp(value, min, max) {
  return Math.min(max, Math.max(min, value));
}
function hexToRgba(hex, alpha) {
  const clean = hex.replace("#", "");
  const r = parseInt(clean.slice(0, 2), 16);
  const g = parseInt(clean.slice(2, 4), 16);
  const b = parseInt(clean.slice(4, 6), 16);
  return `rgba(${r}, ${g}, ${b}, ${alpha})`;
}

// development/web/src/roi-geometry.js
var ROI_FIELDS = ["x", "y", "width", "height"];
var validSourceSize = (source) => Number.isInteger(source?.width) && source.width > 0 && source.width <= 4294967295 && Number.isInteger(source?.height) && source.height > 0 && source.height <= 4294967295;
function roiErrors(value, source = null) {
  if (value === null) return {};
  if (!value || typeof value !== "object" || Array.isArray(value)) return { width: "Enter a rectangle or Reset to full frame." };
  const errors = {};
  const pixels = value.units === "pixels";
  if (Object.keys(value).some((key) => ![...ROI_FIELDS, "units"].includes(key)) || value.units !== void 0 && !["normalized", "pixels"].includes(value.units)) {
    return { width: "Unsupported ROI fields or units." };
  }
  for (const key of ROI_FIELDS) {
    const number2 = value[key];
    const extent = key === "width" || key === "height";
    if (!Number.isFinite(number2) || pixels && !Number.isInteger(number2))
      errors[key] = pixels ? "Enter an integer number of source pixels." : "Enter a finite number.";
    else if (number2 < 0 || extent && number2 === 0)
      errors[key] = extent ? "Extent must be greater than zero." : "Coordinate must not be negative.";
  }
  const limits = pixels ? source || { width: 4294967295, height: 4294967295 } : { width: 1, height: 1 };
  for (const [origin, extent] of [["x", "width"], ["y", "height"]]) {
    if (errors[origin] || errors[extent]) continue;
    if (value[origin] >= limits[extent]) errors[origin] = "Coordinate must be inside the source image.";
    if (value[origin] + value[extent] > limits[extent]) errors[extent] = "Rectangle must fit inside the source image.";
    if (!pixels && source && Math.round((value[origin] + value[extent]) * source[extent]) <= Math.round(value[origin] * source[extent]))
      errors[extent] = "Region must cover at least one source pixel.";
  }
  return errors;
}
function roiPixels(value, source) {
  if (!validSourceSize(source) || Object.keys(roiErrors(value, source)).length) return null;
  if (value === null) return { x: 0, y: 0, width: source.width, height: source.height };
  if (value.units === "pixels") return Object.fromEntries(ROI_FIELDS.map((key) => [key, value[key]]));
  const x = Math.round(value.x * source.width), y = Math.round(value.y * source.height);
  return {
    x,
    y,
    width: Math.round((value.x + value.width) * source.width) - x,
    height: Math.round((value.y + value.height) * source.height) - y
  };
}
function roiKey(value) {
  return value === null ? "null" : JSON.stringify([value?.units || "normalized", ...ROI_FIELDS.map((key) => value?.[key])]);
}
function pointerPosition(clientX, clientY, bounds, cssWidth, cssHeight, videoWidth, videoHeight, source, mirrorX = false) {
  if (![bounds.width, bounds.height, cssWidth, cssHeight, videoWidth, videoHeight].every((value) => Number.isFinite(value) && value > 0) || !validSourceSize(source)) return null;
  const display = calculateContainedRect(cssWidth, cssHeight, videoWidth, videoHeight);
  let x = (clientX - bounds.left) * cssWidth / bounds.width;
  if (mirrorX) x = cssWidth - x;
  const y = (clientY - bounds.top) * cssHeight / bounds.height;
  const sourceX = (x - display.x) * source.width / display.width;
  const sourceY = (y - display.y) * source.height / display.height;
  return {
    x: Math.max(0, Math.min(source.width, sourceX)),
    y: Math.max(0, Math.min(source.height, sourceY)),
    cssX: x,
    cssY: y,
    inside: sourceX >= 0 && sourceY >= 0 && sourceX <= source.width && sourceY <= source.height
  };
}
function dragRegion(mode, start, end, base, source) {
  const clamp3 = (value, max) => Math.max(0, Math.min(max, Math.round(value)));
  if (mode === "move") return {
    ...base,
    x: clamp3(base.x + end.x - start.x, source.width - base.width),
    y: clamp3(base.y + end.y - start.y, source.height - base.height)
  };
  let left = base.x, top = base.y, right = base.x + base.width, bottom = base.y + base.height;
  if (mode.includes("w")) left = clamp3(base.x + end.x - start.x, source.width);
  if (mode.includes("e")) right = clamp3(base.x + base.width + end.x - start.x, source.width);
  if (mode.includes("n")) top = clamp3(base.y + end.y - start.y, source.height);
  if (mode.includes("s")) bottom = clamp3(base.y + base.height + end.y - start.y, source.height);
  return { x: Math.min(left, right), y: Math.min(top, bottom), width: Math.abs(right - left), height: Math.abs(bottom - top) };
}
function regionHandles(box) {
  return [
    ["nw", 0, 0],
    ["n", 0.5, 0],
    ["ne", 1, 0],
    ["e", 1, 0.5],
    ["se", 1, 1],
    ["s", 0.5, 1],
    ["sw", 0, 1],
    ["w", 0, 0.5]
  ].map(([mode, x, y]) => ({ mode, x: box.x + x * box.width, y: box.y + y * box.height }));
}
function hitRegion(point, box) {
  if (!box) return "outside";
  const distance = (handle2) => Math.hypot(handle2.x - point.cssX, handle2.y - point.cssY);
  const handle = regionHandles(box).filter((handle2) => Math.abs(handle2.x - point.cssX) <= 8 && Math.abs(handle2.y - point.cssY) <= 8).sort((a, b) => distance(a) - distance(b))[0];
  if (handle) return handle.mode;
  return point.cssX >= box.x && point.cssX <= box.x + box.width && point.cssY >= box.y && point.cssY <= box.y + box.height ? "move" : "outside";
}

// development/web/src/pipeline-input-client.js
var INPUT_VERSION = "1.0.0";
var targetKey = (target2) => JSON.stringify([target2?.port, target2?.elementPath]);
var validTarget = (target2) => target2?.port === "roi" && Array.isArray(target2.elementPath) && Object.keys(target2).every((key) => ["port", "elementPath"].includes(key)) && target2.elementPath.length > 0 && target2.elementPath.length <= 16 && target2.elementPath.every((name) => typeof name === "string" && name.length > 0 && [...name].length <= 128 && !/[\x00-\x1f\x7f]/.test(name));
var InputRequestError = class extends Error {
  constructor(code, message2, outcomeUnknown = false) {
    super(message2);
    this.code = code;
    this.outcomeUnknown = outcomeUnknown;
  }
};
var PipelineInputClient = class {
  constructor({
    timeoutMs = 1e4,
    setTimer = (callback, delay) => globalThis.setTimeout(callback, delay),
    clearTimer = (timer) => globalThis.clearTimeout(timer)
  } = {}) {
    Object.assign(this, { timeoutMs, setTimer, clearTimer });
    this.pending = /* @__PURE__ */ new Map();
    this.sequence = 0n;
    this.supported = false;
    this.socket = null;
  }
  bind(socket2) {
    this.disconnect(this.socket);
    this.socket = socket2;
  }
  disconnect(socket2) {
    if (socket2 !== this.socket) return;
    this.supported = false;
    for (const entry of this.pending.values()) this.finish(
      entry,
      null,
      new InputRequestError("disconnected", "Control disconnected. Read current state after reconnecting.", entry.sent && entry.request.operation === "set")
    );
    this.socket = null;
  }
  available() {
    return this.supported && this.socket?.readyState === 1;
  }
  finish(entry, result, error2) {
    if (!this.pending.delete(entry.request.requestId)) return;
    this.clearTimer(entry.timer);
    entry.signal?.removeEventListener("abort", entry.abort);
    if (error2) entry.reject(error2);
    else entry.resolve(result);
  }
  async request(input, { signal } = {}) {
    if (!this.available()) throw new InputRequestError("unavailable", "Connect to a server supporting ROI inputs first.");
    if (this.pending.size >= 8) throw new InputRequestError("busy", "Eight input requests are already pending.");
    if (!validTarget(input.target) || !Number.isSafeInteger(input.configurationId) || input.configurationId < 0 || !["get", "set"].includes(input.operation) || input.operation === "get" && (Object.hasOwn(input, "value") || Object.hasOwn(input, "expectedSource")) || input.operation === "set" && (!Object.hasOwn(input, "value") || Object.keys(roiErrors(input.value)).length) || input.expectedSource !== void 0 && !validSourceSize(input.expectedSource) || input.value?.units === "pixels" && !validSourceSize(input.expectedSource)) {
      throw new InputRequestError("invalid-request", "Invalid ROI input request.");
    }
    if (signal?.aborted) throw new InputRequestError("cancelled", "Input request cancelled.");
    const request3 = {
      type: "pipeline_input",
      version: INPUT_VERSION,
      requestId: `roi-${++this.sequence}`,
      operation: input.operation,
      configurationId: input.configurationId,
      target: structuredClone(input.target),
      ...input.operation === "set" ? { value: structuredClone(input.value) } : {},
      ...input.expectedSource ? { expectedSource: { width: input.expectedSource.width, height: input.expectedSource.height } } : {}
    };
    const encoded = JSON.stringify(request3);
    if (new TextEncoder().encode(encoded).length > 8192) throw new InputRequestError("invalid-request", "Input request exceeds 8192 bytes.");
    return new Promise((resolve5, reject) => {
      const entry = { request: request3, resolve: resolve5, reject, signal, sent: false };
      entry.abort = () => this.finish(entry, null, new InputRequestError(
        "cancelled",
        "Request no longer tracked. Read current state before making further changes.",
        entry.sent && request3.operation === "set"
      ));
      entry.timer = this.setTimer(() => this.finish(entry, null, new InputRequestError(
        "timeout",
        "No input reply received. Read current state before making further changes.",
        request3.operation === "set"
      )), this.timeoutMs);
      this.pending.set(request3.requestId, entry);
      signal?.addEventListener("abort", entry.abort, { once: true });
      try {
        entry.sent = true;
        this.socket.send(encoded);
      } catch {
        this.finish(entry, null, new InputRequestError("send-failed", "Input delivery failed. Read current state after reconnecting.", request3.operation === "set"));
      }
    });
  }
  receive(result, socket2) {
    if (result?.type !== "pipeline_input_result" || socket2 !== this.socket) return false;
    const entry = this.pending.get(result.requestId);
    if (!entry) return true;
    const request3 = entry.request;
    const fail = (message2) => this.finish(entry, null, new InputRequestError("invalid-response", message2, request3.operation === "set"));
    const common = ["type", "version", "requestId", "operation", "configurationId", "target", "status"];
    const allowed = [...common, ...result.status === "rejected" ? ["error"] : ["value", "source", "outputIdentity"]];
    if (!validTarget(result.target) || Object.keys(result).some((key) => !allowed.includes(key)) || result.version !== INPUT_VERSION || result.operation !== request3.operation || result.configurationId !== request3.configurationId || targetKey(result.target) !== targetKey(request3.target)) {
      fail("Input reply identity does not match the request. Read current state.");
    } else if (result.status === "rejected" && typeof result.error?.code === "string" && /^[a-z][a-z-]{0,63}$/.test(result.error.code) && typeof result.error?.message === "string" && result.error.message.length > 0 && result.error.message.length <= 256 && Object.keys(result.error).every((key) => ["code", "message"].includes(key))) {
      this.finish(entry, null, new InputRequestError(result.error.code, result.error.message));
    } else if (result.status !== (request3.operation === "get" ? "snapshot" : "accepted") || !Object.hasOwn(result, "value") || Object.keys(roiErrors(result.value, result.source?.available ? result.source : null)).length || typeof result.source?.available !== "boolean" || result.source.available && !validSourceSize(result.source) || Object.keys(result.source).some((key) => !(result.source.available ? ["available", "width", "height"] : ["available"]).includes(key)) || !result.outputIdentity?.producerId || !result.outputIdentity?.inferId || typeof result.outputIdentity.producerId !== "string" || typeof result.outputIdentity.inferId !== "string" || Object.keys(result.outputIdentity).some((key) => !["producerId", "inferId"].includes(key))) {
      fail("Invalid input reply. Read current state.");
    } else this.finish(entry, result);
    return true;
  }
};

// development/web/src/roi-presentation.js
var colors = /* @__PURE__ */ new Map();
var palette = ["#ffcc00", "#00d4ff", "#ff6bcb", "#8bea77", "#ff9559", "#ad9bff"];
function roiColor(identity) {
  const key = JSON.stringify([identity?.producerId || "", identity?.inferId || ""]);
  if (!colors.has(key)) {
    const slot = colors.size;
    colors.set(key, palette[slot] || `hsl(${slot * 137.508 % 360} 85% 65%)`);
  }
  return colors.get(key);
}
function roiStageLabel(identity) {
  const producer = identity?.producerId, stage = identity?.inferId;
  return producer && stage && producer !== stage ? `${stage} (${producer})` : stage || producer || "Inference stage";
}

// development/web/src/models.js
var MODEL_EDIT_ACK_TIMEOUT_MS = 15e3;
function readableText(value) {
  return String(value ?? "").trim();
}
function outputs(value) {
  return Array.isArray(value) ? value.filter((item) => typeof item?.payloadType === "string" && item.payloadType.length > 0 && typeof item.producerId === "string") : [];
}
function inputs(value) {
  return outputs(value).filter((item) => typeof item.consumerId === "string" && item.consumerId.length > 0 && typeof item.inputId === "string" && item.inputId.length > 0);
}
function dependencyProviderTasks(model, models2) {
  return [...new Set(inputs(model.requiredInputs).flatMap((input) => {
    if (!input.producerId) return ["No input connected"];
    const providers = models2.filter((candidate) => candidate.element_name !== model.element_name && outputs(candidate.providedOutputs).some((output) => output.payloadType === input.payloadType && output.producerId === input.producerId));
    if (!providers.length) return ["Selected source unavailable"];
    return providers.map((candidate) => {
      const label = readableText(candidate.task) || readableText(candidate.name) || "Unknown model";
      return candidate.active === false ? `${label} (off)` : label;
    });
  }))];
}
function resolveModelLabels(model) {
  const rawName = readableText(model.name) || "Unknown model";
  const displayName = readableText(model.displayName) || rawName;
  const task = readableText(model.task);
  const runtime = readableText(model.runtime);
  const primaryLabel = task || displayName;
  let secondaryLabel = "";
  if (task) {
    secondaryLabel = runtime ? `${displayName} (${runtime})` : displayName;
  } else if (runtime) {
    secondaryLabel = runtime;
  }
  const fullLabel = secondaryLabel ? `${primaryLabel} - ${secondaryLabel}` : primaryLabel;
  return { primaryLabel, secondaryLabel, fullLabel };
}
var ModelsManager = class {
  constructor() {
    this.container = document.getElementById("models-container");
    this.inputFilterTargets = [];
    this.models = [];
    this.serverModels = [];
    this.saveInProgress = false;
    this.pendingModelEdit = null;
    this.editor = null;
    this.pipelineState = null;
    this.editControls = [];
    this.editMode = false;
    this.editRequested = false;
    this.draftEdits = [];
    this.nextDraftModelId = 0;
    this.insertionButtons = [];
    this.insertionTargets = /* @__PURE__ */ new Map();
    this.editPipelineButton = document.getElementById("editPipelineBtn");
    this.discardButton = document.getElementById("discardPipelineBtn");
    this.discardButton?.addEventListener("click", () => this.discardEdits());
    this.editHint = document.getElementById("modelEditHint");
    this.dialog = document.getElementById("modelPicker");
    this.modelChoice = document.getElementById("modelChoice");
    this.modelPickerSaveButton = document.getElementById("saveModelBtn");
    this.editPipelineButton?.addEventListener("click", () => {
      if (this.editDisabledReason()) return;
      if (this.editMode) this.saveEdits();
      else this.beginEditing();
    });
    document.getElementById("cancelModelBtn")?.addEventListener("click", () => this.dialog.close());
    document.getElementById("modelPickerForm")?.addEventListener("submit", (event) => {
      event.preventDefault();
      this.submitEdit({ ...this.pickerRequest, path: this.modelChoice.value });
      this.dialog.close();
    });
    this._lastModelsSignature = "";
    this.roiPanels = /* @__PURE__ */ new Map();
    this.renderedRoiKeys = /* @__PURE__ */ new Set();
  }
  render(models2, editor = null, pipelineState = null, control = null, inputFilterTargets = []) {
    if (!this.container) return;
    this.inputFilterTargets = inputFilterTargets;
    this.serverModels = models2;
    this.editor = editor;
    this.pipelineState = pipelineState;
    this.control = control;
    if (!pipelineState) this.editRequested = false;
    if (this.saveInProgress) {
      this.acceptSaveReport(models2, editor, pipelineState);
    } else if (this.editMode) {
      const draftInvalidated = editor?.configurationId !== this.draftConfigurationId || pipelineState?.state !== "READY";
      if (draftInvalidated) {
        this.discardEdits();
        this.editNotice = "The pipeline changed outside this editor. The unsaved draft was discarded.";
      }
    }
    if (!this.editMode) this.models = models2;
    this.repaint();
  }
  repaint() {
    this.updatePicker();
    this.updateEditorControls();
    const nextSignature = JSON.stringify([
      this.models.map((model) => ({ ...model, inputPorts: model.inputPorts?.map(({ value, source, ...port2 }) => port2) })),
      this.editor?.modelGroups,
      this.editDisabledReason(),
      this.editMode,
      this.liveControlsDisabledReason(),
      this.control?.pipelineInputVersion,
      this.promptPanels?.generation,
      this.inputFilterTargets
    ]);
    if (nextSignature === this._lastModelsSignature) return;
    this._lastModelsSignature = nextSignature;
    const focusedRoiControl = document.activeElement?.closest?.(".model-roi") ? document.activeElement : null;
    this.renderedRoiKeys = /* @__PURE__ */ new Set();
    this.clearDragPreview();
    this.clearDropTarget();
    this.draggedModel = null;
    window.dispatchEvent(new CustomEvent("roi-panels-change", { detail: { repainting: true } }));
    try {
      this.container.innerHTML = "";
      this.editControls = [];
      this.insertionButtons = [];
      this.insertionTargets = /* @__PURE__ */ new Map();
      if (!this.models.length && !this.inputFilterTargets.length && !this.editMode) {
        this.container.innerHTML = '<div class="models-empty">No models in this pipeline.</div>';
      }
      this.appendModelGroups();
      for (const [key, entry] of this.roiPanels) {
        if (!this.renderedRoiKeys.has(key)) {
          entry.node.open = false;
          entry.node.remove();
          this.roiPanels.delete(key);
        }
      }
      if (focusedRoiControl?.closest?.(".model-roi")?.isConnected) focusedRoiControl.focus({ preventScroll: true });
      else if (focusedRoiControl) document.getElementById("clientOsdControlsBtn")?.focus();
      this.promptPanels?.refresh();
      for (const target2 of this.inputFilterTargets) {
        if (this.editMode || this.models.some((model) => model.elementPath === target2.path)) continue;
        const item = document.createElement("div");
        item.className = "model-item";
        item.setAttribute("data-model-element-name", target2.element);
        const title = document.createElement("span");
        const sameName = this.inputFilterTargets.filter((other) => other.element === target2.element);
        title.textContent = sameName.length > 1 ? target2.path : target2.element;
        this.appendInputFilterButton(item, target2);
        item.appendChild(title);
        this.container.appendChild(item);
      }
      this.updateEditorControls();
    } finally {
      window.dispatchEvent(new CustomEvent("roi-panels-change", { detail: { repainting: false } }));
    }
  }
  appendModelGroups() {
    const remainingGroups = [...this.editor?.modelGroups || []];
    const renderedGroups = /* @__PURE__ */ new Set();
    for (const model of this.models) {
      if (renderedGroups.has(model.modelGroup) && model.modelGroup) continue;
      if (!model.modelGroup) {
        this.container.appendChild(this.createModelItem(model, this.models));
        continue;
      }
      const groupIndex = remainingGroups.findIndex((group) => group.id === model.modelGroup);
      for (const group of remainingGroups.splice(0, groupIndex + 1)) {
        this.appendModelGroup(group.id);
        renderedGroups.add(group.id);
      }
      if (!renderedGroups.has(model.modelGroup)) {
        this.appendModelGroup(model.modelGroup);
        renderedGroups.add(model.modelGroup);
      }
    }
    for (const group of remainingGroups) {
      this.appendModelGroup(group.id);
    }
  }
  appendModelGroup(modelGroupId) {
    const groupModels = this.models.filter((model) => model.modelGroup === modelGroupId);
    if (!groupModels.length && !this.editMode) return;
    if (this.editor?.modelGroups?.length > 1) {
      const heading = document.createElement("p");
      heading.className = "wfr-txt-caption";
      const groupIndex = this.editor.modelGroups.findIndex((group) => group.id === modelGroupId);
      heading.textContent = `Model group ${groupIndex + 1}`;
      this.container.appendChild(heading);
    }
    if (this.editMode) this.appendInsertionButton(modelGroupId, 0);
    for (const [position, model] of groupModels.entries()) {
      this.container.appendChild(this.createModelItem(model, this.models));
      if (this.editMode) this.appendInsertionButton(modelGroupId, position + 1);
    }
  }
  beginEditing() {
    if (this.editDisabledReason()) return;
    if (this.editor.editing) {
      this.showControlError("This pipeline is being edited in another session.");
      return;
    }
    this.editRequested = true;
    this.editNotice = "";
    try {
      ctrlSend({ type: MODEL_EDIT_SESSION, active: true });
    } catch (error2) {
      this.editRequested = false;
      this.showControlError(error2.message);
    }
    this.updateEditorControls();
  }
  acceptEditSession({ active, error: error2 }) {
    if (!this.editRequested) return;
    this.editRequested = false;
    if (!active || !this.pipelineState || this.pipelineState.state !== "READY") {
      if (active) this.releaseEditSession();
      this.showControlError(error2 || "Stop the pipeline before editing models.");
      return;
    }
    this.editMode = true;
    this.draftConfigurationId = this.editor.configurationId;
    this.draftEdits = [];
    this.editNotice = "";
    this.models = structuredClone(this.serverModels);
    this.repaint();
  }
  showControlError(message2) {
    if (this.saveInProgress) {
      this.failSave(message2);
      return;
    }
    this.editNotice = message2;
    this.updateEditorControls();
  }
  discardEdits() {
    if (this.saveInProgress) return;
    if (this.editMode) this.releaseEditSession();
    this.editMode = false;
    this.draftEdits = [];
    this.dialog?.close();
    this.models = this.serverModels;
    this.repaint();
  }
  releaseEditSession() {
    if (!this.pipelineState) return;
    try {
      ctrlSend({ type: MODEL_EDIT_SESSION, active: false });
    } catch (error2) {
      this.editNotice = error2.message;
    }
  }
  saveEdits() {
    if (this.editDisabledReason() || !this.editMode) return;
    if (!this.draftEdits.length) {
      this.discardEdits();
      return;
    }
    this.saveInProgress = true;
    this.remainingModelEdits = [...this.draftEdits];
    this.savedModelNames = /* @__PURE__ */ new Map();
    this.sendNextEdit();
  }
  sendNextEdit() {
    if (!this.remainingModelEdits.length) {
      this.saveInProgress = false;
      this.discardEdits();
      return;
    }
    const { draftName, configurationId, ...change } = this.remainingModelEdits[0];
    if (change.name) change.name = this.savedModelNames.get(change.name) || change.name;
    this.pendingModelEdit = {
      configurationId: this.editor.configurationId,
      change,
      draftName,
      modelNames: this.serverModels.filter((model) => model.modelGroup === change.modelGroup).map((model) => model.element_name)
    };
    try {
      ctrlSend({ type: "model_edit", ...change, configurationId: this.editor.configurationId });
      this.saveTimeout = setTimeout(() => this.failSave("The server did not confirm the save. Reconnect and check the model list before retrying."), MODEL_EDIT_ACK_TIMEOUT_MS);
    } catch (error2) {
      this.failSave(error2.message);
    }
    this.updateEditorControls();
  }
  acceptSaveReport(models2, editor, state2) {
    if (!this.pendingModelEdit || state2?.busy || state2?.pending) return;
    if (!state2 || state2.state !== "READY" || state2.error) {
      this.failSave(state2?.error || "The pipeline is no longer stopped.");
      return;
    }
    if (editor?.configurationId === this.pendingModelEdit.configurationId) return;
    if (editor?.configurationId !== this.pendingModelEdit.configurationId + 1 || !this.savedEditMatchesReport(models2)) {
      this.failSave("The pipeline changed in another client.");
      return;
    }
    clearTimeout(this.saveTimeout);
    if (this.pendingModelEdit.draftName) {
      const added = models2.find((model) => model.modelGroup === this.pendingModelEdit.change.modelGroup && !this.pendingModelEdit.modelNames.includes(model.element_name));
      if (!added) {
        this.failSave("The added model could not be identified.");
        return;
      }
      this.savedModelNames.set(this.pendingModelEdit.draftName, added.element_name);
    }
    this.pendingModelEdit = null;
    this.remainingModelEdits.shift();
    this.sendNextEdit();
  }
  savedEditMatchesReport(models2) {
    const { change, modelNames } = this.pendingModelEdit;
    const groupModels = models2.filter((model) => model.modelGroup === change.modelGroup);
    const expectedNames = [...modelNames];
    const targetIndex = expectedNames.indexOf(change.name);
    if (change.action === "add") {
      const addedModels = groupModels.filter((model) => !modelNames.includes(model.element_name));
      if (addedModels.length !== 1 || addedModels[0].opchainPath !== change.path) return false;
      expectedNames.splice(change.position ?? expectedNames.length, 0, addedModels[0].element_name);
    } else if (change.action === "remove") {
      expectedNames.splice(targetIndex, 1);
    } else if (change.action === "move") {
      expectedNames.splice(targetIndex, 1);
      expectedNames.splice(change.position, 0, change.name);
    } else if (change.action === "replace") {
      const replaced = groupModels.find((model) => model.element_name === change.name);
      if (replaced?.opchainPath !== change.path) return false;
    }
    return JSON.stringify(expectedNames) === JSON.stringify(groupModels.map((model) => model.element_name));
  }
  failSave(message2) {
    clearTimeout(this.saveTimeout);
    this.pendingModelEdit = null;
    this.saveInProgress = false;
    this.editNotice = `Save stopped: ${message2} Showing the server model list; earlier saved changes may have applied.`;
    this.discardEdits();
  }
  appendInsertionButton(modelGroup, position) {
    const row = document.createElement("div");
    row.className = "model-insertion";
    this.insertionTargets.set(JSON.stringify([modelGroup, position]), row);
    this.bindModelDropTarget(row, modelGroup, () => position);
    row.addEventListener("dragleave", (event) => {
      if (!row.contains(event.relatedTarget) && this.dropTarget === row) this.clearDropTarget();
    });
    const button2 = document.createElement("button");
    button2.type = "button";
    button2.className = "control-button model-insert-button";
    const icon2 = document.createElement("span");
    icon2.className = "icon";
    icon2.setAttribute("data-icon", "plus");
    icon2.setAttribute("aria-hidden", "true");
    button2.appendChild(icon2);
    button2.title = "Add model";
    button2.setAttribute("aria-label", `Add model at position ${position + 1}`);
    button2.addEventListener("click", () => this.openPicker(null, { modelGroup, position }));
    row.appendChild(button2);
    this.container.appendChild(row);
    this.insertionButtons.push(button2);
  }
  editDisabledReason() {
    if (this.editRequested) return "Requesting permission to edit the pipeline\u2026";
    if (this.saveInProgress) return "Saving pipeline edits\u2026";
    const state2 = this.pipelineState;
    if (!state2) return "Reconnect to the pipeline to edit models.";
    const serverCommandBlocksEditing = state2.busy && !this.editMode;
    if (serverCommandBlocksEditing || state2.pending) return "Wait for the current pipeline change to finish.";
    if (state2.state !== "READY") return "Stop the pipeline to add, replace, remove or reorder models.";
    if (!this.editor?.modelGroups?.length) return "This pipeline has no editable model group.";
    return "";
  }
  updateEditorControls() {
    const reason = this.editDisabledReason();
    if (this.editPipelineButton) {
      this.editPipelineButton.disabled = Boolean(reason);
      const label = this.editMode ? "Save" : "Edit Pipeline";
      this.editPipelineButton.title = !this.editMode && this.pipelineState && this.pipelineState.state !== "READY" ? "Stop pipeline to edit" : reason || label;
      this.editPipelineButton.setAttribute("aria-label", label);
      this.editPipelineButton.querySelector(".edit-pipeline-label").textContent = label;
      this.editPipelineButton.querySelector(".icon").setAttribute("data-icon", this.editMode ? "check" : "pencil");
      this.editPipelineButton.setAttribute("aria-pressed", String(this.editMode));
    }
    if (this.discardButton) {
      this.discardButton.hidden = !this.editMode;
      this.discardButton.disabled = Boolean(this.saveInProgress);
    }
    const playButton = document.getElementById("playPauseBtn");
    if (playButton) {
      playButton.disabled = this.editMode || this.editRequested || this.editor?.editing || !this.pipelineState || Boolean(this.pipelineState.busy || this.pipelineState.pending);
      playButton.title = this.editMode ? "Save or discard changes to run the pipeline again" : this.editor?.editing ? "This pipeline is being edited in another session." : playButton.getAttribute("aria-label");
    }
    this.updateDisabledTooltip(
      "editTooltipAnchor",
      "editDisabledTooltip",
      this.editPipelineButton,
      this.editPipelineButton?.disabled ? this.editPipelineButton.title : ""
    );
    this.updateDisabledTooltip(
      "playTooltipAnchor",
      "playDisabledTooltip",
      playButton,
      this.editMode ? "Save or discard changes to run the pipeline again" : ""
    );
    for (const button2 of this.insertionButtons) {
      button2.disabled = Boolean(reason);
    }
    if (this.editHint) {
      this.editHint.textContent = reason || this.editNotice || "";
      this.editHint.hidden = !this.editHint.textContent;
    }
    for (const { control, label, limitation, item, toolbar, editableModelGroup } of this.editControls) {
      const editable = this.editMode && editableModelGroup;
      control.hidden = !editable;
      toolbar.hidden = !editable;
      item.classList.toggle("model-editable", editable);
      const disabled = Boolean(!editable || reason || limitation);
      control.title = reason || limitation || label;
      if (control.classList.contains("model-drag-handle")) {
        control.setAttribute("aria-disabled", String(disabled));
        item.draggable = !disabled;
      } else {
        control.disabled = disabled;
      }
    }
    if (this.modelPickerSaveButton) {
      const staleSelection = this.pickerRequest?.configurationId !== this.editor?.configurationId;
      this.modelPickerSaveButton.disabled = Boolean(reason || staleSelection || !this.modelChoice?.value);
      const hint = document.getElementById("modelPickerHint");
      hint.textContent = reason || (staleSelection ? "The model list changed. Close this dialog and select again." : this.pickerRequest?.action === "replace" ? "Replace reloads the selected JSON and clears this model\u2019s input connections, including for the same file." : "Only OpChains with model files already installed on the server are listed.");
    }
  }
  updateDisabledTooltip(anchorId, tooltipId, button2, message2) {
    const anchor = document.getElementById(anchorId);
    const tooltip = document.getElementById(tooltipId);
    if (!anchor || !tooltip || !button2) return;
    tooltip.textContent = message2;
    anchor.classList.toggle("has-tooltip", Boolean(message2));
    anchor.tabIndex = message2 ? 0 : -1;
    anchor.setAttribute("aria-label", button2.getAttribute("aria-label"));
    anchor.setAttribute("aria-describedby", tooltipId);
    if (message2) button2.title = "";
  }
  submitEdit(change) {
    if (!this.editMode || this.editDisabledReason() || !this.editor.modelGroups.some((group) => group.id === change.modelGroup)) {
      return;
    }
    const modelGroupModels = this.models.filter((model) => model.modelGroup === change.modelGroup);
    const target2 = modelGroupModels.find((model) => model.element_name === change.name);
    const hasValidTarget = change.action === "add" || target2 !== void 0;
    const hasValidPosition = change.position === void 0 || Number.isInteger(change.position) && change.position >= 0 && change.position < modelGroupModels.length + (change.action === "add" ? 1 : 0);
    if (!hasValidTarget || !hasValidPosition) return;
    const opChainEntry = this.editor.availableOpChains?.find((opChain) => opChain.path === change.path);
    if (change.action === "add" || change.action === "replace") {
      if (!opChainEntry) return;
      const replacement = {
        ...opChainEntry,
        opchainPath: change.path,
        modelGroup: change.modelGroup,
        element_name: target2?.element_name || this.createDraftModelName(),
        active: target2?.active ?? true,
        connected: true,
        requiredInputs: [],
        providedOutputs: []
      };
      if (change.action === "replace") modelGroupModels.splice(modelGroupModels.indexOf(target2), 1, replacement);
      else {
        change = { ...change, draftName: replacement.element_name };
        modelGroupModels.splice(change.position ?? modelGroupModels.length, 0, replacement);
      }
    } else if (change.action === "remove") {
      modelGroupModels.splice(modelGroupModels.indexOf(target2), 1);
    } else if (change.action === "move") {
      modelGroupModels.splice(modelGroupModels.indexOf(target2), 1);
      modelGroupModels.splice(change.position, 0, target2);
    } else {
      return;
    }
    const groupIndex = this.editor.modelGroups.findIndex((group) => group.id === change.modelGroup);
    const followingGroups = this.editor.modelGroups.slice(groupIndex).map((group) => group.id);
    const first = this.models.findIndex((model) => followingGroups.includes(model.modelGroup));
    this.models = this.models.filter((model) => model.modelGroup !== change.modelGroup);
    this.models.splice(first < 0 ? this.models.length : first, 0, ...modelGroupModels);
    this.draftEdits.push(change);
    this.repaint();
  }
  createDraftModelName() {
    let name;
    do {
      name = `draft-model-${++this.nextDraftModelId}`;
    } while (this.models.some((model) => model.element_name === name));
    return name;
  }
  openPicker(model = null, insertion = null) {
    if (!this.editMode || this.editDisabledReason()) return;
    this.pickerRequest = {
      action: model ? "replace" : "add",
      name: model?.element_name,
      modelGroup: model?.modelGroup,
      configurationId: this.editor.configurationId,
      ...insertion
    };
    document.getElementById("modelPickerTitle").textContent = model ? "Replace model" : "Add model";
    this.modelPickerSaveButton.textContent = model ? "Replace" : "Add";
    this.pickerPath = model?.opchainPath || "";
    this.availableOpChainsSignature = "";
    this.updatePicker();
    if (model && [...this.modelChoice.options].some((option) => option.value === model.opchainPath)) {
      this.modelChoice.value = model.opchainPath;
    }
    this.updateEditorControls();
    this.dialog.showModal();
    try {
      ctrlSend({ type: "refresh_available_opchains" });
    } catch (error2) {
      document.getElementById("modelPickerHint").textContent = error2.message;
      this.modelPickerSaveButton.disabled = true;
    }
  }
  updatePicker() {
    if (!this.modelChoice) return;
    const availableOpChains = this.editor?.availableOpChains || [];
    const signature = JSON.stringify(availableOpChains);
    if (signature === this.availableOpChainsSignature) return;
    this.availableOpChainsSignature = signature;
    const selection = this.modelChoice.value || this.pickerPath;
    this.modelChoice.innerHTML = "";
    if (!availableOpChains.length) {
      const empty = document.createElement("option");
      empty.value = "";
      empty.textContent = "No installed models available";
      this.modelChoice.appendChild(empty);
    }
    for (const opChain of availableOpChains) {
      const option = document.createElement("option");
      option.value = opChain.path;
      option.textContent = `${resolveModelLabels(opChain).fullLabel} \u2014 ${opChain.path}`;
      this.modelChoice.appendChild(option);
    }
    if (availableOpChains.some((opChain) => opChain.path === selection)) this.modelChoice.value = selection;
  }
  appendEditControls(item, model, models2) {
    const toolbar = document.createElement("div");
    toolbar.className = "model-edit-actions";
    const modelGroupModels = models2.filter((candidate) => candidate.modelGroup === model.modelGroup);
    const position = modelGroupModels.indexOf(model);
    const modelLabel = resolveModelLabels(model).fullLabel;
    const addButton2 = (label, text3, action, limitation = "") => {
      const button2 = document.createElement("button");
      button2.type = "button";
      button2.className = "control-button";
      button2.textContent = text3;
      button2.setAttribute("aria-label", `${label} ${modelLabel}`);
      button2.setAttribute("aria-describedby", "modelEditHint");
      button2.addEventListener("click", action);
      toolbar.appendChild(button2);
      this.editControls.push({
        control: button2,
        label: `${label} ${modelLabel}`,
        item,
        toolbar,
        editableModelGroup: Boolean(model.modelGroup),
        limitation: model.modelGroup ? limitation : "This model is outside an editable model group."
      });
      return button2;
    };
    const handle = document.createElement("span");
    handle.className = "model-drag-handle";
    handle.textContent = "\u283F";
    handle.setAttribute("aria-hidden", "true");
    this.editControls.push({
      control: handle,
      label: `Drag to reorder ${modelLabel}`,
      item,
      toolbar,
      editableModelGroup: Boolean(model.modelGroup),
      limitation: modelGroupModels.length < 2 ? "Add another model to this model group to reorder." : ""
    });
    item.appendChild(handle);
    this.bindModelReordering(item, handle, model, position);
    addButton2("Replace", "Replace", () => this.openPicker(model));
    const remove = addButton2("Remove", "", () => this.submitEdit({ action: "remove", name: model.element_name, modelGroup: model.modelGroup }));
    remove.classList.add("model-remove");
    const icon2 = document.createElement("span");
    icon2.className = "icon";
    icon2.setAttribute("data-icon", "trash-2");
    icon2.setAttribute("aria-hidden", "true");
    remove.appendChild(icon2);
    item.appendChild(toolbar);
    if (model.modelGroup && model.connected === false) {
      const error2 = document.createElement("p");
      error2.className = "model-link-error wfr-txt-body--sm";
      error2.textContent = "Links incomplete. Edit this model group to reconnect its models.";
      item.appendChild(error2);
    }
  }
  clearDropTarget() {
    this.dropTarget?.classList.remove("model-drop-target");
    this.dropTarget = null;
  }
  dropDestination(modelGroup, boundary) {
    if (!this.editMode || this.editDisabledReason() || this.draggedModel?.modelGroup !== modelGroup) return null;
    const destination = boundary - (this.draggedModel.position < boundary ? 1 : 0);
    return destination === this.draggedModel.position ? null : destination;
  }
  showDropTarget(modelGroup, boundary) {
    this.dropTarget = this.insertionTargets.get(JSON.stringify([modelGroup, boundary])) || null;
    this.dropTarget?.classList.add("model-drop-target");
  }
  clearDragPreview() {
    this.dragPreview?.remove();
    this.dragPreview = null;
  }
  createDragPreview(item, bounds) {
    this.clearDragPreview();
    const preview = item.cloneNode(true);
    preview.classList.add("model-drag-preview");
    preview.setAttribute("aria-hidden", "true");
    for (const node2 of preview.querySelectorAll("[id]")) node2.removeAttribute("id");
    preview.style.width = `${bounds.width}px`;
    preview.style.height = `${bounds.height}px`;
    const originalSelects = item.querySelectorAll("select");
    preview.querySelectorAll("select").forEach((select, index) => {
      select.value = originalSelects[index].value;
    });
    document.body.appendChild(preview);
    this.dragPreview = preview;
    return preview;
  }
  bindModelDropTarget(element2, modelGroup, boundaryAt) {
    element2.addEventListener("dragover", (event) => {
      this.clearDropTarget();
      const boundary = boundaryAt(event);
      if (this.dropDestination(modelGroup, boundary) === null) return;
      event.preventDefault();
      event.dataTransfer.dropEffect = "move";
      this.showDropTarget(modelGroup, boundary);
    });
    element2.addEventListener("drop", (event) => {
      event.preventDefault();
      const destination = this.dropDestination(modelGroup, boundaryAt(event));
      this.clearDragPreview();
      this.clearDropTarget();
      if (destination !== null) this.submitEdit({ action: "move", ...this.draggedModel, position: destination });
      this.draggedModel = null;
    });
  }
  bindModelReordering(item, handle, model, position) {
    this.bindModelDropTarget(item, model.modelGroup, (event) => {
      const bounds = item.getBoundingClientRect();
      const midpoint = bounds.top + bounds.height / 2;
      return position + (event.clientY >= midpoint ? 1 : 0);
    });
    item.addEventListener("pointerdown", (event) => {
      const control = event.target.closest("button, input, select, textarea, a, summary");
      item.draggable = handle.getAttribute("aria-disabled") === "false" && !control;
    });
    item.addEventListener("dragstart", (event) => {
      if (!item.draggable || handle.getAttribute("aria-disabled") !== "false") {
        event.preventDefault();
        return;
      }
      this.clearDropTarget();
      this.draggedModel = { name: model.element_name, modelGroup: model.modelGroup, configurationId: this.editor.configurationId, position };
      item.classList.add("model-dragging");
      const bounds = item.getBoundingClientRect();
      const preview = this.createDragPreview(item, bounds);
      event.dataTransfer.setDragImage(preview, event.clientX - bounds.left, event.clientY - bounds.top);
      event.dataTransfer.setData("text/plain", model.element_name);
      event.dataTransfer.effectAllowed = "move";
    });
    item.addEventListener("dragend", () => {
      item.classList.remove("model-dragging");
      this.clearDragPreview();
      this.clearDropTarget();
      this.draggedModel = null;
    });
    item.addEventListener("dragleave", (event) => {
      if (!item.contains(event.relatedTarget)) this.clearDropTarget();
    });
  }
  updateDependencyInfo(info, model, models2) {
    if (!info) return;
    const requiredInputs = inputs(model.requiredInputs);
    const descriptions = dependencyProviderTasks(model, models2);
    const items = descriptions.length ? descriptions : ["No input connected"];
    info.setAttribute("aria-label", `Depends on: ${items.join(", ")}`);
    const inactiveSource = model.active === true && models2.some((candidate) => candidate.element_name !== model.element_name && candidate.active === false && outputs(candidate.providedOutputs).some((output) => requiredInputs.some((input) => input.producerId && input.producerId === output.producerId && input.payloadType === output.payloadType)));
    info.classList.toggle("model-dependency-warning", inactiveSource);
    const list2 = info.querySelector("ul");
    list2.innerHTML = "";
    for (const description of items) {
      const entry = document.createElement("li");
      entry.textContent = description;
      list2.appendChild(entry);
    }
  }
  appendInputFilterButton(item, target2) {
    const row = document.createElement("div");
    row.className = "model-input-filter";
    const label = document.createElement("span");
    label.className = "wfr-txt-caption";
    label.textContent = "Detection input";
    const button2 = document.createElement("button");
    button2.type = "button";
    button2.className = "control-button";
    button2.textContent = "Add filter";
    button2.setAttribute("aria-label", `Add input filter to ${target2.element}`);
    button2.disabled = Boolean(this.liveControlsDisabledReason());
    button2.addEventListener("click", () => window.dispatchEvent(new CustomEvent("open-detection-filter", { detail: target2 })));
    row.append(label, button2);
    item.appendChild(row);
  }
  createModelItem(model, models2) {
    const item = document.createElement("div");
    item.className = "model-item";
    item.classList.toggle("model-edit-mode", this.editMode);
    item.setAttribute("data-model-name", model.name || "");
    item.setAttribute("data-model-element-name", model.element_name || "");
    item.classList.toggle("model-active", Boolean(model.active));
    const target2 = this.inputFilterTargets.find((input) => input.path === model.elementPath);
    if (target2 && !this.editMode) this.appendInputFilterButton(item, target2);
    const modelInfo = this.createModelInfo(model);
    this.appendInputSelectors(modelInfo.querySelector(".model-copy"), item, model, models2);
    const modelActions = document.createElement("div");
    modelActions.className = "model-actions";
    if (inputs(model.requiredInputs).length) {
      modelActions.appendChild(this.createDependencyInfo(model, models2));
    }
    modelActions.appendChild(this.createModelToggle(model, item));
    item.append(modelInfo, modelActions);
    this.appendEditControls(item, model, models2);
    this.mountRoi(item, model);
    this.promptPanels?.mount(item, model, this.liveControlsDisabledReason());
    return item;
  }
  mountRoi(item, model) {
    const port2 = model.inputPorts?.find((port3) => port3.port === "roi");
    if (!validTarget(port2?.target)) return;
    const key = targetKey(port2.target);
    this.renderedRoiKeys.add(key);
    let entry = this.roiPanels.get(key);
    if (!entry) {
      const node2 = document.createElement("details");
      node2.className = "model-roi";
      const summary = document.createElement("summary");
      summary.className = "model-roi-summary wfr-txt-body--sm";
      const swatch = document.createElement("span");
      swatch.className = "roi-swatch";
      swatch.setAttribute("aria-hidden", "true");
      const label = document.createElement("span");
      label.textContent = "Region of interest";
      const stage = document.createElement("span");
      stage.className = "roi-stage wfr-txt-caption";
      summary.append(swatch, label, stage);
      node2.append(summary);
      entry = { node: node2, summary, stage };
      node2.addEventListener("toggle", () => window.dispatchEvent(new CustomEvent("roi-editor-toggle", {
        detail: { host: node2, target: entry.port.target, label: entry.label }
      })));
      this.roiPanels.set(key, entry);
    }
    entry.port = port2;
    entry.label = resolveModelLabels(model).fullLabel;
    const path = JSON.stringify(port2.target.elementPath);
    entry.summary.setAttribute("data-roi-target", path);
    entry.summary.setAttribute("aria-label", `Region of interest for ${entry.label} ${path}`);
    entry.summary.title = path;
    entry.stage.textContent = roiStageLabel(port2.outputIdentity);
    entry.node.style.setProperty("--roi-color", roiColor(port2.outputIdentity));
    item.append(entry.node);
  }
  createModelInfo(model) {
    const modelLabels = resolveModelLabels(model);
    const modelInfo = document.createElement("div");
    modelInfo.className = "model-info";
    const modelCopy = document.createElement("div");
    modelCopy.className = "model-copy";
    modelCopy.title = modelLabels.fullLabel;
    const modelTask = document.createElement("div");
    modelTask.className = "model-task wfr-txt-label";
    modelTask.textContent = modelLabels.primaryLabel;
    modelCopy.appendChild(modelTask);
    if (modelLabels.secondaryLabel) {
      const modelDetails = document.createElement("div");
      modelDetails.className = "model-details wfr-txt-caption";
      modelDetails.textContent = modelLabels.secondaryLabel;
      modelCopy.appendChild(modelDetails);
    }
    modelInfo.appendChild(modelCopy);
    return modelInfo;
  }
  appendInputSelectors(modelCopy, item, model, models2) {
    const modelLabels = resolveModelLabels(model);
    const requiredInputs = inputs(model.requiredInputs);
    const inputSelectors = /* @__PURE__ */ new Map();
    for (const input of requiredInputs) {
      const label = document.createElement("label");
      label.className = "model-input-binding";
      label.textContent = `${input.consumerId}/${input.inputId} \u2014 ${input.payloadType.split(".").at(-1)} `;
      const select = document.createElement("select");
      inputSelectors.set(input, select);
      select.disabled = Boolean(this.liveControlsDisabledReason());
      select.title = this.liveControlsDisabledReason();
      select.setAttribute("aria-label", `Input source for ${modelLabels.fullLabel}, ${input.consumerId}/${input.inputId}, ${input.payloadType}`);
      const addOption = (id, text3, disabled = false) => {
        const option = document.createElement("option");
        option.value = id;
        option.textContent = text3;
        option.disabled = disabled;
        select.appendChild(option);
      };
      addOption("", "Not connected");
      const candidates = models2.filter((candidate) => candidate.element_name !== model.element_name).flatMap((candidate) => outputs(candidate.providedOutputs).filter((output) => output.producerId && output.payloadType === input.payloadType && outputs(model.availableInputs).some((upstream) => upstream.payloadType === output.payloadType && upstream.producerId === output.producerId)).map((output) => ({ ...output, label: resolveModelLabels(candidate).fullLabel })));
      const counts = /* @__PURE__ */ new Map();
      for (const candidate of candidates) {
        counts.set(candidate.producerId, (counts.get(candidate.producerId) || 0) + 1);
      }
      const seen = /* @__PURE__ */ new Set();
      for (const candidate of candidates) {
        if (seen.has(candidate.producerId)) continue;
        seen.add(candidate.producerId);
        const ambiguous = counts.get(candidate.producerId) !== 1;
        addOption(candidate.producerId, `${candidate.label} \u2014 ${candidate.producerId}${ambiguous ? " (ambiguous)" : ""}`, ambiguous);
      }
      if (input.producerId && !seen.has(input.producerId)) {
        addOption(input.producerId, `Unavailable: ${input.producerId}`, true);
      }
      select.value = input.producerId;
      select.addEventListener("change", () => {
        if (this.liveControlsDisabledReason()) return;
        const bindings = requiredInputs.map((entry) => ({
          consumerId: entry.consumerId,
          inputId: entry.inputId,
          payloadType: entry.payloadType,
          producerId: inputSelectors.get(entry).value
        }));
        this._lastModelsSignature = "";
        try {
          ctrlSend({ type: "model_inputs", name: model.element_name, bindings });
          this.updateDependencyInfo(
            item.querySelector(".model-dependency-info"),
            { ...model, requiredInputs: bindings },
            models2
          );
        } catch (error2) {
          select.value = input.producerId;
          console.error("Error connecting model input:", error2);
        }
      });
      label.appendChild(select);
      modelCopy.appendChild(label);
    }
  }
  createDependencyInfo(model, models2) {
    const dependencyInfo = document.createElement("div");
    dependencyInfo.className = "model-dependency-info";
    dependencyInfo.setAttribute("tabindex", "0");
    const dependencyIcon = document.createElement("span");
    dependencyIcon.className = "model-dependency-icon icon";
    dependencyIcon.setAttribute("data-icon", "info");
    dependencyIcon.setAttribute("aria-hidden", "true");
    const dependencyPopup = document.createElement("div");
    dependencyPopup.className = "model-dependency-popup wfr-txt-caption";
    dependencyPopup.setAttribute("role", "tooltip");
    const dependencyHeading = document.createElement("div");
    dependencyHeading.className = "model-dependency-heading";
    dependencyHeading.textContent = "Depends on:";
    dependencyPopup.appendChild(dependencyHeading);
    const dependencyList = document.createElement("ul");
    dependencyPopup.appendChild(dependencyList);
    dependencyInfo.append(dependencyIcon, dependencyPopup);
    this.updateDependencyInfo(dependencyInfo, model, models2);
    return dependencyInfo;
  }
  createModelToggle(model, item) {
    const toggleLabel = document.createElement("label");
    toggleLabel.className = "model-toggle-switch";
    const toggle = document.createElement("input");
    toggle.type = "checkbox";
    toggle.setAttribute("role", "switch");
    toggle.checked = Boolean(model.active);
    toggle.setAttribute("aria-label", `Toggle ${resolveModelLabels(model).fullLabel}`);
    toggle.disabled = Boolean(this.liveControlsDisabledReason());
    toggle.title = this.liveControlsDisabledReason();
    const toggleTrack = document.createElement("span");
    toggleTrack.className = "model-toggle-track";
    toggleTrack.setAttribute("aria-hidden", "true");
    const toggleThumb = document.createElement("span");
    toggleThumb.className = "model-toggle-thumb";
    toggleTrack.appendChild(toggleThumb);
    toggleLabel.append(toggle, toggleTrack);
    toggle.addEventListener("change", () => {
      const shouldBeActive = toggle.checked;
      this.handleToggle(model, shouldBeActive, item, toggle);
    });
    return toggleLabel;
  }
  liveControlsDisabledReason() {
    if (this.editMode) return "Save or discard model list edits before changing models or input connections.";
    if (this.editRequested || this.editor?.editing) return "This pipeline is being edited in another session.";
    if (!this.pipelineState) return "Reconnect to the pipeline to change models or input connections.";
    if (this.pipelineState.busy || this.pipelineState.pending) return "Wait for the current pipeline change to finish.";
    return "";
  }
  handleToggle(model, shouldBeActive, item, toggle) {
    if (this.liveControlsDisabledReason() || model.active === shouldBeActive) {
      return;
    }
    const previousActive = model.active;
    const hadFocus = document.activeElement === toggle;
    toggle.disabled = true;
    item.classList.add("model-pending");
    model.active = shouldBeActive;
    item.classList.toggle("model-active", shouldBeActive);
    try {
      ctrlSend({ type: "model_toggle", name: model.element_name });
    } catch (error2) {
      console.error("Error toggling model:", error2);
      model.active = previousActive;
      toggle.checked = previousActive;
      item.classList.toggle("model-active", previousActive);
    } finally {
      toggle.disabled = false;
      item.classList.remove("model-pending");
      if (hadFocus) toggle.focus();
    }
  }
};
var modelsManager = new ModelsManager();

// development/web/src/control-messages.js
var MAX_CONTROL_TEXT_BYTES = 1024 * 1024;
function encodeControlText(message2) {
  const payload = JSON.stringify(message2);
  if (new Blob([payload]).size > MAX_CONTROL_TEXT_BYTES) {
    throw new Error("Control requests must fit within 1 MiB. Reduce the parameter values and retry.");
  }
  return payload;
}
function parseControlMessage(raw) {
  let data;
  try {
    data = JSON.parse(raw);
  } catch {
    return null;
  }
  if (!data || typeof data !== "object" || Array.isArray(data)) {
    return null;
  }
  if (["prompt_capabilities", "prompt_ack", "prompt_error", "prompt_failure"].includes(data.type)) {
    return data.version === 1 ? { kind: "prompt", data } : null;
  }
  if (["list_detection_filters", "describe_filter_parameters", "set_detection_filter"].includes(data.type)) {
    return { kind: "filter", data };
  }
  if (["model_edit_session", "control_error", "pipeline_input_result"].includes(data.type)) {
    return { kind: "control", data };
  }
  if (data.type !== void 0) {
    return null;
  }
  return { kind: "status", data };
}
function sendConnected(socket2, message2, openState) {
  if (!socket2 || socket2.readyState !== openState) {
    return false;
  }
  try {
    if (message2.binaryPayload instanceof Uint8Array) {
      const { binaryPayload, ...command } = message2;
      const header = new TextEncoder().encode(JSON.stringify(command));
      if (header.length > 1024 || (socket2.bufferedAmount || 0) !== 0) {
        return false;
      }
      const prefix = new Uint8Array(4);
      new DataView(prefix.buffer).setUint32(0, header.length, true);
      socket2.send(new Blob([prefix, header, binaryPayload]));
    } else {
      socket2.send(JSON.stringify(message2));
    }
    return true;
  } catch {
    return false;
  }
}

// development/web/src/ctrlws.js
var CTRL_PROTO = location.protocol === "https:" ? "wss" : "ws";
var CTRL_HOST = location.hostname;
var CTRL_PORT = window.OPK_CONFIG && window.OPK_CONFIG.ctrlPort || (location.port || (location.protocol === "https:" ? 443 : 80));
var CTRL_URL = `${CTRL_PROTO}://${CTRL_HOST}:${CTRL_PORT}/ws`;
var MODEL_EDIT_SESSION = "model_edit_session";
var ctrl = null;
var inputClient = new PipelineInputClient();
var requestPipelineInput = (request3, options) => inputClient.request(request3, options);
var roiInputsAvailable = () => inputClient.available();
var ctrlReconnectDelay = 1e3;
var CTRL_RECONNECT_DELAY_MAX = 15e3;
var CTRL_BACKOFF_FACTOR = 1.1;
function connectCtrl(manual = false) {
  if (ctrl && (ctrl.readyState === WebSocket.OPEN || ctrl.readyState === WebSocket.CONNECTING)) {
    return;
  }
  if (manual) {
    ctrlReconnectDelay = 1e3;
  }
  const socket2 = new WebSocket(CTRL_URL);
  ctrl = socket2;
  inputClient.bind(socket2);
  socket2.onopen = () => {
    if (ctrl !== socket2) return;
    ctrlReconnectDelay = 1e3;
  };
  socket2.onmessage = (event) => {
    if (ctrl !== socket2) return;
    const message2 = parseControlMessage(event.data);
    if (!message2) {
      return;
    }
    const { data } = message2;
    if (message2.kind === "filter") {
      window.dispatchEvent(new CustomEvent("detection-filter-reply", { detail: data }));
      return;
    }
    if (message2.kind === "prompt") {
      modelsManager.promptPanels?.receive(data);
      return;
    }
    if (data.type === "pipeline_input_result") {
      inputClient.receive(data, socket2);
      return;
    }
    if (data.type === MODEL_EDIT_SESSION) {
      modelsManager.acceptEditSession(data);
      return;
    }
    if (data.type === "control_error") {
      modelsManager.showControlError(data.error);
      return;
    }
    inputClient.supported = data.control?.pipelineInputVersion === INPUT_VERSION;
    if (data.pipeline_state && typeof data.pipeline_state === "object") {
      enableAudioButton(data.pipeline_state.audio);
      enableMicrophoneButton(data.pipeline_state.microphone);
      setPipelineState(data.pipeline_state);
      window.dispatchEvent(new CustomEvent("pipeline-state-change", { detail: data.pipeline_state }));
    }
    if (Array.isArray(data.models)) {
      if (Array.isArray(data.prompt_targets)) {
        modelsManager.promptPanels?.inventory(data.prompt_targets, data.model_editor?.configurationId);
      }
      window.dispatchEvent(new CustomEvent("models-change", { detail: data.models }));
      modelsManager.render(data.models, data.model_editor, data.pipeline_state, data.control, data.inputFilterTargets);
    }
  };
  socket2.onerror = () => {
    ;
  };
  socket2.onclose = () => {
    if (ctrl !== socket2) return;
    inputClient.disconnect(socket2);
    modelsManager.promptPanels?.disconnect();
    setPipelineState(null);
    modelsManager.render(modelsManager.serverModels, modelsManager.editor, null);
    window.dispatchEvent(new CustomEvent("pipeline-state-change", { detail: null }));
    enableMicrophoneButton(false);
    setTimeout(() => {
      if (ctrl !== socket2) return;
      ctrlReconnectDelay = Math.min(ctrlReconnectDelay * CTRL_BACKOFF_FACTOR, CTRL_RECONNECT_DELAY_MAX);
      connectCtrl();
    }, ctrlReconnectDelay);
  };
}
function ctrlSend(obj) {
  const payload = encodeControlText(obj);
  if (ctrl && ctrl.readyState === WebSocket.OPEN) {
    ctrl.send(payload);
    return true;
  }
  connectCtrl();
  throw new Error("Control connection lost; reconnect before making changes");
}
function ctrlSendPrompt(message2) {
  return sendConnected(ctrl, message2, WebSocket.OPEN);
}
connectCtrl();

// development/web/src/detection-filters.js
var byId = (id) => document.getElementById(id);
var dialog = byId("filterPicker");
var memberSelect = byId("filterMember");
var script = byId("filterScript");
var scriptHint = byId("filterScriptHint");
var params = byId("filterParams");
var message = byId("filterMessage");
var setDetectionFilterButton = byId("setDetectionFilter");
var status2 = byId("filterStatus");
var target;
var pending = false;
var parametersReady = false;
function parameterField({ name, kind, defaultLabel }) {
  const group = document.createElement("div");
  const label = document.createElement("label");
  const input = document.createElement(kind === "boolean" ? "select" : "input");
  input.name = name;
  input.dataset.kind = kind;
  label.textContent = kind === "json" ? `${name} (JSON value)` : name;
  if (kind === "boolean") {
    input.add(new Option("True", "true"));
    input.add(new Option("False", "false"));
  } else if (kind === "integer" || kind === "number") {
    input.type = "number";
    input.step = kind === "integer" ? "1" : "any";
  }
  input.required = kind !== "string";
  label.appendChild(input);
  if (defaultLabel !== void 0) {
    const overrideLabel = document.createElement("label");
    const override = document.createElement("input");
    override.type = "checkbox";
    input.disabled = true;
    override.addEventListener("change", () => {
      input.disabled = !override.checked;
    });
    overrideLabel.append(override, `Override default (${defaultLabel})`);
    group.append(label, overrideLabel);
  } else {
    group.appendChild(label);
  }
  return group;
}
function parameterValues() {
  const values = /* @__PURE__ */ Object.create(null);
  for (const input of params.querySelectorAll("[data-kind]:enabled")) {
    const { kind } = input.dataset;
    if (kind === "integer" || kind === "number") {
      values[input.name] = input.valueAsNumber;
      if (kind === "integer" && !Number.isSafeInteger(input.valueAsNumber))
        throw new Error(`Enter a safe integer for ${input.name}.`);
    } else if (kind === "boolean") {
      values[input.name] = input.value === "true";
    } else if (kind === "json") {
      try {
        values[input.name] = JSON.parse(input.value, (_key, value) => {
          if (typeof value === "number" && Math.abs(value) > Number.MAX_SAFE_INTEGER)
            throw new RangeError(`Numbers in ${input.name} must be within the safe integer range.`);
          return value;
        });
      } catch (error2) {
        if (error2 instanceof SyntaxError)
          throw new Error(`Enter a valid JSON value for ${input.name}.`);
        throw error2;
      }
    } else {
      values[input.name] = input.value;
    }
  }
  return values;
}
function setPending(value) {
  pending = value;
  byId("cancelFilter").disabled = value;
  memberSelect.disabled = value;
  script.disabled = value;
  params.inert = value;
  setDetectionFilterButton.disabled = value || !memberSelect.value || !parametersReady;
}
function request(command) {
  setPending(true);
  try {
    ctrlSend(command);
  } catch (error2) {
    setPending(false);
    message.textContent = error2.message;
  }
}
window.addEventListener("open-detection-filter", ({ detail }) => {
  target = detail;
  byId("filterTitle").textContent = `Add input filter to ${target.element}`;
  memberSelect.replaceChildren(...target.memberIds.map((id) => new Option(id, id)));
  byId("filterMemberField").hidden = target.memberIds.length === 1;
  const prompt = new Option("Select a script");
  prompt.disabled = true;
  script.replaceChildren(prompt, new Option("No filter", ""));
  script.selectedIndex = 0;
  scriptHint.hidden = true;
  parametersReady = false;
  params.replaceChildren();
  message.textContent = "Loading scripts\u2026";
  dialog.showModal();
  request({ type: "list_detection_filters" });
});
script.addEventListener("change", () => {
  params.replaceChildren();
  parametersReady = script.value === "";
  if (parametersReady) {
    message.textContent = "";
    setPending(false);
    return;
  }
  message.textContent = "Reading script parameters\u2026";
  request({ type: "describe_filter_parameters", script: script.value });
});
dialog.addEventListener("cancel", (event) => {
  if (pending) event.preventDefault();
});
byId("cancelFilter").addEventListener("click", () => {
  if (!pending) dialog.close();
});
byId("filterForm").addEventListener("submit", (event) => {
  event.preventDefault();
  if (pending || !parametersReady) return;
  try {
    const settings = parameterValues();
    message.textContent = script.value ? "Loading filter\u2026" : "Disabling filter\u2026";
    request({
      type: "set_detection_filter",
      targetId: target.targetId,
      memberId: memberSelect.value,
      script: script.value,
      params: settings
    });
  } catch (error2) {
    message.textContent = error2.message;
  }
});
window.addEventListener("detection-filter-reply", ({ detail: reply }) => {
  setPending(false);
  if (reply.error) {
    message.textContent = reply.error;
    return;
  }
  if (reply.type === "list_detection_filters") {
    scriptHint.textContent = `Save your .py filters in ${reply.scriptDirectory} on the system running OPK, then reopen Add filter.`;
    scriptHint.hidden = false;
    script.append(...reply.scripts.map((name) => new Option(name, name)));
    message.textContent = reply.scripts.length ? "" : "No installed filter scripts.";
  } else if (reply.type === "describe_filter_parameters") {
    params.replaceChildren(...reply.parameters.map(parameterField));
    parametersReady = true;
    setDetectionFilterButton.disabled = false;
    message.textContent = reply.parameters.length ? "" : "This script takes no parameters.";
  } else {
    const action = reply.script ? `Loaded ${reply.script}` : "Disabled filter";
    status2.textContent = `${action} on ${reply.element} (${reply.memberId}).`;
    dialog.close();
  }
});
window.addEventListener("pipeline-state-change", ({ detail: state2 }) => {
  const canSetDetectionFilter = ["PLAYING", "PAUSED"].includes(state2?.state);
  if (!canSetDetectionFilter) {
    dialog.close();
    status2.textContent = "";
  }
});

// development/web/src/output-panels.js
var STORAGE_KEY = "opk-layout:output-panels:v1";
var panels = {
  inference: {
    button: document.getElementById("toggleInferenceOutput"),
    section: document.querySelector("[data-inference-output-section]"),
    label: "inference output"
  },
  metrics: {
    button: document.getElementById("togglePerformanceOutput"),
    section: document.querySelector("[data-performance-metrics-section]"),
    label: "performance metrics"
  },
  debug: {
    button: document.getElementById("toggleDebugOutput"),
    section: document.querySelector("[data-debug-log-section]"),
    label: "debug log"
  }
};
var panelKeys = Object.keys(panels);
var DEFAULT_VISIBILITY = {
  inference: true,
  metrics: false,
  debug: false
};
var visibility = readVisibility();
function readVisibility() {
  try {
    const raw = localStorage.getItem(STORAGE_KEY);
    if (!raw) {
      return { ...DEFAULT_VISIBILITY };
    }
    const stored = JSON.parse(raw);
    return Object.fromEntries(
      panelKeys.map((key) => [
        key,
        typeof stored[key] === "boolean" ? stored[key] : DEFAULT_VISIBILITY[key]
      ])
    );
  } catch {
    localStorage.removeItem(STORAGE_KEY);
    return { ...DEFAULT_VISIBILITY };
  }
}
function persistVisibility() {
  localStorage.setItem(STORAGE_KEY, JSON.stringify(visibility));
}
function visiblePanelKeys() {
  return panelKeys.filter((key) => visibility[key] !== false);
}
function setPanelSectionVisibility(panel3, visible) {
  if (panel3.section) {
    panel3.section.hidden = !visible;
  }
}
function setPanelButtonState(panel3, visible) {
  if (!panel3.button) {
    return;
  }
  panel3.button.setAttribute("aria-pressed", visible ? "true" : "false");
  panel3.button.setAttribute("aria-label", (visible ? "Hide " : "Show ") + panel3.label);
}
function applyPanelState(key) {
  const panel3 = panels[key];
  const visible = visibility[key] !== false;
  setPanelSectionVisibility(panel3, visible);
  setPanelButtonState(panel3, visible);
}
function dispatchVisibilityChange(visiblePanels) {
  document.body.classList.toggle("output-panels-empty", visiblePanels.length === 0);
  window.dispatchEvent(new CustomEvent("output-panels-change", {
    detail: {
      visiblePanels
    }
  }));
}
function updatePanelVisibility(visiblePanels) {
  for (const key of panelKeys) {
    applyPanelState(key);
  }
  dispatchVisibilityChange(visiblePanels);
}
function applyVisibility({ animate = false } = {}) {
  const visiblePanels = visiblePanelKeys();
  const update = () => updatePanelVisibility(visiblePanels);
  if (animate && window.animateBottomDockHeightChange) {
    window.animateBottomDockHeightChange(update);
  } else {
    update();
  }
}
for (const key of panelKeys) {
  panels[key].button?.addEventListener("click", () => {
    visibility = {
      ...visibility,
      [key]: visibility[key] === false
    };
    persistVisibility();
    applyVisibility({ animate: true });
  });
}
applyVisibility();

// development/web/src/layout-resize.js
var root = document.documentElement;
var sidePanel = document.getElementById("sidePanel");
var sideHandle = document.getElementById("sidePanelResizeHandle");
var dock = document.querySelector(".bottom-dock");
var dockPanels = document.querySelector(".bottom-dock-panels");
var dockHandle = document.getElementById("bottomDockResizeHandle");
var dockColumnHandles = [...document.querySelectorAll("[data-bottom-column-resize]")];
var dockSections = {
  metrics: document.querySelector("[data-performance-metrics-section]"),
  inference: document.querySelector("[data-inference-output-section]"),
  debug: document.querySelector("[data-debug-log-section]")
};
var sidebarStorageKey = "opk-layout:sidebar-width:v1";
var dockStorageKey = "opk-layout:bottom-dock-height:v1";
var dockColumnStorageKey = "opk-layout:bottom-dock-columns:v1";
var dockColumnKeys = ["inference", "metrics", "debug"];
var dockColumnVariables = {
  metrics: "--bottom-metrics-column",
  inference: "--bottom-inference-column",
  debug: "--bottom-debug-column"
};
var dockColumnFitFrame = null;
var dockColumnTransitionFitFrame = null;
var dockHeightAnimationFrame = null;
function px(value) {
  const parsed = Number.parseFloat(value);
  return Number.isFinite(parsed) ? parsed : null;
}
function clamp2(value, min, max) {
  return Math.min(Math.max(value, min), max);
}
function sidebarLimits() {
  const viewport = window.innerWidth || 1200;
  return {
    min: 280,
    max: Math.max(340, Math.min(560, viewport * 0.48))
  };
}
function dockLimits() {
  const viewport = window.innerHeight || 900;
  return {
    min: 116,
    max: Math.max(220, Math.min(560, viewport * 0.62))
  };
}
function visibleDockColumnKeys() {
  return dockColumnKeys.filter((key) => {
    const section = dockSections[key];
    return section && !section.hidden && getComputedStyle(section).display !== "none";
  });
}
function configureDockColumnHandles() {
  const visibleKeys = visibleDockColumnKeys();
  dockColumnKeys.forEach((key) => {
    if (dockSections[key]) {
      dockSections[key].style.gridArea = key;
    }
  });
  dockColumnHandles.forEach((handle, index) => {
    const leftKey = visibleKeys[index];
    const rightKey = visibleKeys[index + 1];
    const active = Boolean(leftKey && rightKey);
    handle.hidden = !active;
    if (active) {
      handle.dataset.bottomColumnResize = `${leftKey}-${rightKey}`;
      handle.style.gridArea = `resize${index}`;
    } else {
      handle.style.gridArea = "";
    }
  });
  if (!dockPanels)
    return;
  const columns = [];
  const areas = [];
  visibleKeys.forEach((key, index) => {
    columns.push(`var(${dockColumnVariables[key]})`);
    areas.push(key);
    if (index < visibleKeys.length - 1) {
      columns.push("10px");
      areas.push(`resize${index}`);
    }
  });
  dockPanels.style.gridTemplateColumns = columns.length ? columns.join(" ") : "minmax(0, 1fr)";
  dockPanels.style.gridTemplateAreas = areas.length ? `"${areas.join(" ")}"` : "none";
}
function visibleDockColumnHandles() {
  return dockColumnHandles.filter((handle) => !handle.hidden && getComputedStyle(handle).display !== "none");
}
function dockColumnHandleWidth() {
  const handle = visibleDockColumnHandles()[0];
  const width = handle ? handle.getBoundingClientRect().width : 10;
  return width || 10;
}
function dockColumnAvailableWidth() {
  if (!dockPanels) return 0;
  const handleSpace = visibleDockColumnHandles().length * dockColumnHandleWidth();
  return Math.max(0, dockPanels.getBoundingClientRect().width - handleSpace);
}
function debugFilterMinimumWidth() {
  const panel3 = dockSections.debug;
  if (!panel3 || !panel3.getBoundingClientRect().width) return 0;
  const filters = panel3.querySelector(".debug-log-filters");
  const groups = filters.querySelectorAll('[role="group"]');
  const inset = panel3.getBoundingClientRect().width - filters.getBoundingClientRect().width;
  const widest = Math.max(...Array.from(groups, (group) => group.getBoundingClientRect().width));
  return Math.ceil(inset + widest);
}
function dockColumnMinimums(available2, visibleKeys = visibleDockColumnKeys()) {
  const compact = available2 < 900;
  const minimums = {
    metrics: compact ? 180 : 220,
    inference: compact ? 220 : 260,
    debug: Math.max(compact ? 220 : 260, debugFilterMinimumWidth())
  };
  const total = visibleKeys.reduce((sum, key) => sum + minimums[key], 0);
  if (total <= available2) return minimums;
  const debugWidth = visibleKeys.includes("debug") ? minimums.debug : 0;
  const otherTotal = total - debugWidth;
  const scale = otherTotal ? Math.max(0, available2 - debugWidth) / otherTotal : 0;
  return {
    metrics: minimums.metrics * scale,
    inference: minimums.inference * scale,
    debug: Math.min(minimums.debug, available2)
  };
}
function defaultDockColumnWidths() {
  const available2 = dockColumnAvailableWidth();
  const visibleKeys = visibleDockColumnKeys();
  const evenWidth = visibleKeys.length ? available2 / visibleKeys.length : 0;
  return Object.fromEntries(dockColumnKeys.map((key) => [
    key,
    visibleKeys.includes(key) ? evenWidth : 0
  ]));
}
function readDockColumnWidths() {
  const visibleKeys = visibleDockColumnKeys();
  const measured = {};
  for (const key of dockColumnKeys) {
    measured[key] = dockSections[key]?.getBoundingClientRect().width || 0;
  }
  if (visibleKeys.length && visibleKeys.every((key) => measured[key] > 0))
    return measured;
  return defaultDockColumnWidths();
}
function normalizeDockColumnWidths(widths) {
  const available2 = dockColumnAvailableWidth();
  const visibleKeys = visibleDockColumnKeys();
  if (!available2)
    return widths;
  if (!visibleKeys.length)
    return Object.fromEntries(dockColumnKeys.map((key) => [key, 0]));
  const minimums = dockColumnMinimums(available2, visibleKeys);
  const next = Object.fromEntries(dockColumnKeys.map((key) => {
    if (!visibleKeys.includes(key)) {
      return [key, 0];
    }
    const requestedWidth = Number.isFinite(widths[key]) ? widths[key] : 0;
    return [key, Math.max(minimums[key], requestedWidth)];
  }));
  let total = visibleKeys.reduce((sum, key) => sum + next[key], 0);
  if (total > available2) {
    let excess = total - available2;
    for (const key of ["inference", "metrics", "debug"].filter((item) => visibleKeys.includes(item))) {
      const shrinkable = Math.max(0, next[key] - minimums[key]);
      const shrink = Math.min(shrinkable, excess);
      next[key] -= shrink;
      excess -= shrink;
      if (excess <= 0)
        break;
    }
  } else if (total < available2) {
    const extra = available2 - total;
    const expandableTotal = visibleKeys.reduce((sum, key) => sum + next[key], 0) || 1;
    for (const key of visibleKeys) {
      next[key] += extra * next[key] / expandableTotal;
    }
  }
  return next;
}
function setDockColumnWidths(widths, persist2 = false) {
  configureDockColumnHandles();
  if (!dockPanels || !visibleDockColumnKeys().length)
    return;
  const next = normalizeDockColumnWidths(widths);
  root.style.setProperty("--bottom-metrics-column", `${Math.round(next.metrics)}px`);
  root.style.setProperty("--bottom-inference-column", `${Math.round(next.inference)}px`);
  root.style.setProperty("--bottom-debug-column", `${Math.round(next.debug)}px`);
  if (persist2) {
    localStorage.setItem(dockColumnStorageKey, JSON.stringify({
      metrics: Math.round(next.metrics),
      inference: Math.round(next.inference),
      debug: Math.round(next.debug)
    }));
  }
}
function setEqualDockColumnWidths(persist2 = false) {
  configureDockColumnHandles();
  setDockColumnWidths(defaultDockColumnWidths(), persist2);
}
function scheduleDockColumnFit(persist2 = false) {
  if (dockColumnFitFrame)
    cancelAnimationFrame(dockColumnFitFrame);
  dockColumnFitFrame = requestAnimationFrame(() => {
    dockColumnFitFrame = null;
    setDockColumnWidths(readDockColumnWidths(), persist2);
  });
}
function fitDockColumnsDuringTransition(duration = 260) {
  const startedAt = performance.now();
  if (dockColumnTransitionFitFrame)
    cancelAnimationFrame(dockColumnTransitionFitFrame);
  const fit = () => {
    setDockColumnWidths(readDockColumnWidths());
    if (performance.now() - startedAt < duration) {
      dockColumnTransitionFitFrame = requestAnimationFrame(fit);
      return;
    }
    dockColumnTransitionFitFrame = null;
    scheduleDockColumnFit();
  };
  dockColumnTransitionFitFrame = requestAnimationFrame(fit);
}
function setSidebarWidth(width, persist2 = false) {
  const { min, max } = sidebarLimits();
  const nextWidth = clamp2(width, min, max);
  root.style.setProperty("--sidebar-width", `${nextWidth}px`);
  scheduleDockColumnFit(persist2);
  if (persist2) {
    localStorage.setItem(sidebarStorageKey, String(Math.round(nextWidth)));
  }
}
function setDockHeight(height, persist2 = false) {
  const { min, max } = dockLimits();
  const nextHeight = clamp2(height, min, max);
  root.style.setProperty("--bottom-dock-height", `${nextHeight}px`);
  if (persist2) {
    localStorage.setItem(dockStorageKey, String(Math.round(nextHeight)));
  }
}
function dockTargetHeight() {
  const style = getComputedStyle(root);
  const expandedHeight = px(style.getPropertyValue("--bottom-dock-height")) || 244;
  const collapsedHeight = px(style.getPropertyValue("--bottom-dock-collapsed-height")) || 48;
  const outputsHidden = document.body.classList.contains("outputs-hidden");
  const outputsEmpty = document.body.classList.contains("output-panels-empty");
  if (outputsHidden)
    return 0;
  return outputsEmpty ? collapsedHeight : expandedHeight;
}
function easeOutCubic(progress) {
  return 1 - Math.pow(1 - progress, 3);
}
function animateBottomDockHeightChange(change) {
  const mainContent = document.querySelector(".main-content");
  if (!mainContent || !dock) {
    change();
    return;
  }
  if (dockHeightAnimationFrame)
    cancelAnimationFrame(dockHeightAnimationFrame);
  const startHeight = dock.getBoundingClientRect().height;
  mainContent.style.setProperty("--bottom-dock-current-height", `${startHeight}px`);
  change();
  const endHeight = dockTargetHeight();
  if (Math.abs(startHeight - endHeight) < 1 || window.matchMedia("(prefers-reduced-motion: reduce)").matches) {
    mainContent.style.setProperty("--bottom-dock-current-height", `${endHeight}px`);
    requestAnimationFrame(() => mainContent.style.removeProperty("--bottom-dock-current-height"));
    scheduleDockColumnFit();
    return;
  }
  const startedAt = performance.now();
  const duration = 220;
  const step = (now) => {
    const progress = clamp2((now - startedAt) / duration, 0, 1);
    const nextHeight = startHeight + (endHeight - startHeight) * easeOutCubic(progress);
    mainContent.style.setProperty("--bottom-dock-current-height", `${nextHeight}px`);
    if (progress < 1) {
      dockHeightAnimationFrame = requestAnimationFrame(step);
      return;
    }
    dockHeightAnimationFrame = null;
    mainContent.style.setProperty("--bottom-dock-current-height", `${endHeight}px`);
    requestAnimationFrame(() => mainContent.style.removeProperty("--bottom-dock-current-height"));
    scheduleDockColumnFit();
  };
  dockHeightAnimationFrame = requestAnimationFrame(step);
}
window.animateBottomDockHeightChange = animateBottomDockHeightChange;
function restoreLayoutSizes() {
  const storedSidebarWidth = px(localStorage.getItem(sidebarStorageKey));
  if (storedSidebarWidth) {
    setSidebarWidth(storedSidebarWidth);
  }
  const storedDockHeight = px(localStorage.getItem(dockStorageKey));
  if (storedDockHeight) {
    setDockHeight(storedDockHeight);
  }
  try {
    const storedDockColumns = JSON.parse(localStorage.getItem(dockColumnStorageKey) || "null");
    if (storedDockColumns && dockColumnKeys.every((key) => px(storedDockColumns[key]))) {
      setDockColumnWidths(storedDockColumns);
    }
  } catch {
    localStorage.removeItem(dockColumnStorageKey);
  }
}
function startSidebarResize(event) {
  if (event.button !== void 0 && event.button !== 0) return;
  if (!sidePanel) return;
  event.preventDefault();
  const startX = event.clientX;
  const startWidth = sidePanel.getBoundingClientRect().width;
  document.body.classList.add("is-resizing-layout", "is-resizing-sidebar");
  sideHandle?.setPointerCapture?.(event.pointerId);
  const move = (moveEvent) => {
    setSidebarWidth(startWidth + moveEvent.clientX - startX);
  };
  const stop = () => {
    document.body.classList.remove("is-resizing-layout", "is-resizing-sidebar");
    const currentWidth = px(getComputedStyle(root).getPropertyValue("--sidebar-width")) || startWidth;
    setSidebarWidth(currentWidth, true);
    window.removeEventListener("pointermove", move);
    window.removeEventListener("pointerup", stop);
    window.removeEventListener("pointercancel", stop);
  };
  window.addEventListener("pointermove", move);
  window.addEventListener("pointerup", stop, { once: true });
  window.addEventListener("pointercancel", stop, { once: true });
}
function startDockResize(event) {
  if (event.button !== void 0 && event.button !== 0) return;
  if (!dock) return;
  event.preventDefault();
  const startY = event.clientY;
  const startHeight = dock.getBoundingClientRect().height;
  document.body.classList.add("is-resizing-layout", "is-resizing-bottom-dock");
  dockHandle?.setPointerCapture?.(event.pointerId);
  const move = (moveEvent) => {
    setDockHeight(startHeight + startY - moveEvent.clientY);
  };
  const stop = () => {
    document.body.classList.remove("is-resizing-layout", "is-resizing-bottom-dock");
    const currentHeight = px(getComputedStyle(root).getPropertyValue("--bottom-dock-height")) || startHeight;
    setDockHeight(currentHeight, true);
    window.removeEventListener("pointermove", move);
    window.removeEventListener("pointerup", stop);
    window.removeEventListener("pointercancel", stop);
  };
  window.addEventListener("pointermove", move);
  window.addEventListener("pointerup", stop, { once: true });
  window.addEventListener("pointercancel", stop, { once: true });
}
function startDockColumnResize(event) {
  if (event.button !== void 0 && event.button !== 0) return;
  if (!dock || !visibleDockColumnHandles().includes(event.currentTarget)) return;
  const resizeTarget = event.currentTarget.dataset.bottomColumnResize;
  const [leftKey, rightKey] = resizeTarget.split("-");
  if (!dockSections[leftKey] || !dockSections[rightKey]) return;
  event.preventDefault();
  const startX = event.clientX;
  const startWidths = readDockColumnWidths();
  const pairWidth = startWidths[leftKey] + startWidths[rightKey];
  const minimums = dockColumnMinimums(dockColumnAvailableWidth());
  const pairMinimumTotal = minimums[leftKey] + minimums[rightKey];
  const minScale = pairMinimumTotal > pairWidth ? pairWidth / pairMinimumTotal : 1;
  const minLeft = minimums[leftKey] * minScale;
  const minRight = minimums[rightKey] * minScale;
  document.body.classList.add("is-resizing-layout", "is-resizing-bottom-column");
  event.currentTarget.setPointerCapture?.(event.pointerId);
  const move = (moveEvent) => {
    const delta = moveEvent.clientX - startX;
    const nextLeft = clamp2(startWidths[leftKey] + delta, minLeft, pairWidth - minRight);
    const nextWidths = {
      ...startWidths,
      [leftKey]: nextLeft,
      [rightKey]: pairWidth - nextLeft
    };
    setDockColumnWidths(nextWidths);
  };
  const stop = () => {
    document.body.classList.remove("is-resizing-layout", "is-resizing-bottom-column");
    setDockColumnWidths(readDockColumnWidths(), true);
    window.removeEventListener("pointermove", move);
    window.removeEventListener("pointerup", stop);
    window.removeEventListener("pointercancel", stop);
  };
  window.addEventListener("pointermove", move);
  window.addEventListener("pointerup", stop, { once: true });
  window.addEventListener("pointercancel", stop, { once: true });
}
restoreLayoutSizes();
configureDockColumnHandles();
if (visibleDockColumnKeys().length > 1) {
  setEqualDockColumnWidths();
} else {
  scheduleDockColumnFit();
}
if (dockPanels && "ResizeObserver" in window) {
  const dockPanelsResizeObserver = new ResizeObserver(() => {
    scheduleDockColumnFit();
  });
  dockPanelsResizeObserver.observe(dockPanels);
}
sideHandle?.addEventListener("pointerdown", startSidebarResize);
dockHandle?.addEventListener("pointerdown", startDockResize);
dockColumnHandles.forEach((handle) => handle.addEventListener("pointerdown", startDockColumnResize));
window.addEventListener("resize", () => {
  const currentSidebarWidth = px(getComputedStyle(root).getPropertyValue("--sidebar-width"));
  if (currentSidebarWidth) setSidebarWidth(currentSidebarWidth, true);
  const currentDockHeight = px(getComputedStyle(root).getPropertyValue("--bottom-dock-height"));
  if (currentDockHeight) setDockHeight(currentDockHeight, true);
  scheduleDockColumnFit(true);
});
window.addEventListener("output-panels-change", (event) => {
  configureDockColumnHandles();
  const visiblePanelCount = event.detail?.visiblePanels?.length || 0;
  if (visiblePanelCount > 1) {
    requestAnimationFrame(() => setEqualDockColumnWidths(true));
    return;
  }
  scheduleDockColumnFit(true);
});
window.addEventListener("video-layout-change", () => {
  configureDockColumnHandles();
  fitDockColumnsDuringTransition();
});
document.querySelector(".card-body")?.addEventListener("transitionend", (event) => {
  if (event.propertyName === "grid-template-columns") {
    scheduleDockColumnFit();
  }
});
document.querySelector(".main-content")?.addEventListener("transitionend", (event) => {
  if (["--bottom-dock-current-height", "grid-template-rows"].includes(event.propertyName)) {
    scheduleDockColumnFit();
  }
});

// development/web/src/video-layout.js
var sidebarButton = document.getElementById("sidebarVisibilityBtn");
var outputsButton = document.getElementById("outputsVisibilityBtn");
var videoFeedButton = document.getElementById("toggleVideoFeedBtn");
var videoFeedIcon = document.getElementById("toggleVideoFeedIcon");
var sidebarVisible = localStorage.getItem("opk-layout:sidebar-visible:v1") !== "false";
var outputsVisible = localStorage.getItem("opk-video:outputs-visible:v1") !== "false";
var videoFeedHidden = localStorage.getItem("opk-video:feed-hidden:v1") === "true";
function notifyVideoLayoutChange() {
  const detail = { sidebarVisible, outputsVisible, videoFeedHidden };
  window.dispatchEvent(new CustomEvent("video-layout-change", { detail }));
  requestAnimationFrame(() => {
    window.dispatchEvent(new CustomEvent("video-layout-change", { detail }));
  });
}
function setSidebarVisible(visible) {
  sidebarVisible = visible;
  document.body.classList.toggle("sidebar-hidden", !sidebarVisible);
  localStorage.setItem("opk-layout:sidebar-visible:v1", sidebarVisible ? "true" : "false");
  sidebarButton?.setAttribute("aria-pressed", sidebarVisible ? "true" : "false");
  notifyVideoLayoutChange();
}
function setVideoFeedHidden(hidden) {
  videoFeedHidden = hidden;
  document.body.classList.toggle("video-feed-hidden", videoFeedHidden);
  localStorage.setItem("opk-video:feed-hidden:v1", videoFeedHidden ? "true" : "false");
  if (videoFeedButton) {
    videoFeedButton.setAttribute("aria-label", videoFeedHidden ? "Show video feed" : "Hide video feed");
    videoFeedButton.setAttribute("aria-pressed", videoFeedHidden ? "true" : "false");
    videoFeedButton.dataset.tooltip = videoFeedHidden ? "Show video feed" : "Hide video feed";
  }
  if (videoFeedIcon) {
    videoFeedIcon.dataset.icon = videoFeedHidden ? "eye" : "eye-off";
  }
  notifyVideoLayoutChange();
}
function setOutputsVisible(visible, { animate = true } = {}) {
  const update = () => {
    outputsVisible = visible;
    document.body.classList.toggle("outputs-hidden", !outputsVisible);
    localStorage.setItem("opk-video:outputs-visible:v1", outputsVisible ? "true" : "false");
    outputsButton?.setAttribute("aria-pressed", outputsVisible ? "true" : "false");
  };
  if (animate && window.animateBottomDockHeightChange) {
    window.animateBottomDockHeightChange(update);
  } else {
    update();
  }
  notifyVideoLayoutChange();
}
setSidebarVisible(sidebarVisible);
setVideoFeedHidden(videoFeedHidden);
setOutputsVisible(outputsVisible, { animate: false });
sidebarButton?.addEventListener("click", () => {
  setSidebarVisible(!sidebarVisible);
});
outputsButton?.addEventListener("click", () => {
  setOutputsVisible(!outputsVisible);
});
videoFeedButton?.addEventListener("click", () => {
  setVideoFeedHidden(!videoFeedHidden);
});

// development/web/src/performance-low-pass.js
var DISPLAY_INTERVAL_MS = 1e3;
var SMOOTHING_WEIGHT = 0.5;
function smoothValue(value, previous, digits) {
  if (value === null || previous === null || !Number.isFinite(value) || !Number.isFinite(previous)) return value;
  return Number((previous * (1 - SMOOTHING_WEIGHT) + value * SMOOTHING_WEIGHT).toFixed(digits));
}
function createPerformanceLowPass() {
  let lastDisplayAt = -Infinity;
  let previousRows = /* @__PURE__ */ new Map();
  return (rows, now = performance.now()) => {
    if (!rows.length) {
      lastDisplayAt = -Infinity;
      previousRows.clear();
      return [];
    }
    if (now - lastDisplayAt < DISPLAY_INTERVAL_MS) return null;
    const counts = /* @__PURE__ */ new Map();
    for (const row of rows) if (row.key) counts.set(row.key, (counts.get(row.key) || 0) + 1);
    const identified = (row) => row.key && counts.get(row.key) === 1;
    const filtered = rows.map((row) => {
      const previous = identified(row) ? previousRows.get(row.key) : null;
      if (!previous || previous.unit !== row.unit) return { ...row };
      const digits = row.unit === "fps" ? 1 : 2;
      return {
        ...row,
        current: smoothValue(row.current, previous.current, digits),
        p95: smoothValue(row.p95, previous.p95, digits)
      };
    });
    previousRows = new Map(filtered.filter(identified).map((row) => [row.key, row]));
    lastDisplayAt = now;
    return filtered;
  };
}

// development/web/src/performance-data.js
var available = (value) => typeof value === "number" && Number.isFinite(value) && value >= 0;
var scopeLabel = (timing) => typeof timing.name === "string" && timing.name.length ? timing.name : typeof timing.scopeId === "string" && timing.scopeId.length ? timing.scopeId : "Unnamed scope";
function publishedPrecision(value, digits) {
  const scale = 10 ** digits;
  const scaled = value * scale;
  const lower = Math.floor(scaled);
  if (Number.isInteger(value * 2 ** (digits + 1)) && scaled - lower === 0.5 && lower % 2 === 0) {
    return lower / scale;
  }
  return Number(value.toFixed(digits));
}
function performanceRows(measurements) {
  const rows = [];
  for (const measurement of measurements || []) {
    const producer = measurement.producer;
    const key = (kind, id) => producer?.component && producer?.instanceId && id ? JSON.stringify([producer.component, producer.instanceId, kind, id]) : null;
    for (const timing of measurement.timings || []) {
      if (!timing) continue;
      rows.push({
        key: key("timing", timing.scopeId),
        stage: scopeLabel(timing),
        unit: "ms",
        current: available(timing.meanMs) ? publishedPrecision(timing.meanMs, 2) : null,
        p95: available(timing.p95Ms) ? publishedPrecision(timing.p95Ms, 2) : null
      });
    }
    if (measurement.frameRate) {
      rows.push({
        key: key("frameRate", "fps"),
        stage: "Pipeline",
        unit: "fps",
        current: available(measurement.frameRate.fps) ? publishedPrecision(measurement.frameRate.fps, 1) : null,
        p95: null
      });
    }
  }
  const counts = /* @__PURE__ */ new Map();
  for (const row of rows) if (row.key) counts.set(row.key, (counts.get(row.key) || 0) + 1);
  for (const row of rows) if (counts.get(row.key) > 1) row.key = null;
  return rows.filter((row) => row.current !== null || row.p95 !== null);
}
function formatMetricValue(value, unit) {
  if (!available(value)) return "";
  return unit === "fps" ? `${value.toFixed(1)} FPS` : `${value.toFixed(2)}ms`;
}
function formatPerformanceLines(measurement) {
  const rows = [];
  if (measurement.pixelFormat) rows.push(["Pixel format", measurement.pixelFormat]);
  for (const timing of measurement.timings || []) {
    if (!timing) continue;
    let value = available(timing.meanMs) ? `${publishedPrecision(timing.meanMs, 2).toFixed(2).padStart(7)}ms` : "  --.--ms";
    if (available(timing.p95Ms)) value += ` (p95: ${publishedPrecision(timing.p95Ms, 2).toFixed(2)}ms)`;
    rows.push([scopeLabel(timing), value]);
  }
  if (measurement.frameRate) {
    const fps = measurement.frameRate.fps;
    rows.push(["Pipeline", available(fps) ? `${publishedPrecision(fps, 1).toFixed(1).padStart(6)} FPS` : "   --.- FPS"]);
  }
  return rows.map(([name, value]) => `${name.padEnd(24)}: ${value}`);
}

// development/web/src/performance-metrics.js
var body = document.getElementById("performanceMetricsBody");
var copyButton2 = document.getElementById("copyPerformanceMetricsBtn");
var currentRows = [];
var filterMetrics = createPerformanceLowPass();
function createCell(text3, className) {
  const cell = document.createElement("td");
  if (className) {
    cell.className = className;
  }
  cell.textContent = String(text3 ?? "");
  return cell;
}
function renderEmptyRow() {
  const row = document.createElement("tr");
  const cell = createCell("No metrics yet", "performance-metrics-empty");
  cell.colSpan = 3;
  row.appendChild(cell);
  return row;
}
function renderMetricRow(metric) {
  const row = document.createElement("tr");
  row.appendChild(createCell(metric.stage));
  row.appendChild(createCell(formatMetricValue(metric.current, metric.unit)));
  row.appendChild(createCell(formatMetricValue(metric.p95, metric.unit)));
  return row;
}
function renderRows(rows) {
  if (!body) return;
  currentRows = rows;
  updateCopyButtonState2();
  body.replaceChildren(...rows.length ? rows.map(renderMetricRow) : [renderEmptyRow()]);
}
function renderPerformanceMetrics(performance2) {
  const measurements = Array.isArray(performance2?.measurements) ? performance2.measurements : [];
  const rows = filterMetrics(performanceRows(measurements));
  if (rows !== null) renderRows(rows);
}
function updateCopyButtonState2() {
  setCopyButtonAvailable(copyButton2, currentRows.length > 0);
}
function getMetricsText() {
  if (!currentRows.length) return "";
  return [
    "Stage	Current	P95",
    ...currentRows.map((row) => `${row.stage}	${formatMetricValue(row.current, row.unit)}	${formatMetricValue(row.p95, row.unit)}`)
  ].join("\n");
}
copyButton2?.addEventListener("click", () => {
  copyTextWithFeedback(copyButton2, getMetricsText());
});
window.addEventListener("metadata-message", (event) => {
  if (event.detail?.performance) {
    renderPerformanceMetrics(event.detail.performance);
  }
});
updateCopyButtonState2();

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-observation-state.js
var TrackObservationState;
(function(TrackObservationState2) {
  TrackObservationState2[TrackObservationState2["Unspecified"] = 0] = "Unspecified";
  TrackObservationState2[TrackObservationState2["Observed"] = 1] = "Observed";
  TrackObservationState2[TrackObservationState2["Predicted"] = 2] = "Predicted";
})(TrackObservationState || (TrackObservationState = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/tracking-time-source.js
var TrackingTimeSource;
(function(TrackingTimeSource2) {
  TrackingTimeSource2[TrackingTimeSource2["Unspecified"] = 0] = "Unspecified";
  TrackingTimeSource2[TrackingTimeSource2["MediaDelta"] = 1] = "MediaDelta";
  TrackingTimeSource2[TrackingTimeSource2["FallbackDelta"] = 2] = "FallbackDelta";
})(TrackingTimeSource || (TrackingTimeSource = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-association-kind.js
var TrackAssociationKind;
(function(TrackAssociationKind2) {
  TrackAssociationKind2[TrackAssociationKind2["Unspecified"] = 0] = "Unspecified";
  TrackAssociationKind2[TrackAssociationKind2["New"] = 1] = "New";
  TrackAssociationKind2[TrackAssociationKind2["IoUScore"] = 2] = "IoUScore";
  TrackAssociationKind2[TrackAssociationKind2["CosineScore"] = 3] = "CosineScore";
  TrackAssociationKind2[TrackAssociationKind2["Reacquired"] = 4] = "Reacquired";
})(TrackAssociationKind || (TrackAssociationKind = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/coordinate-units.js
var CoordinateUnits;
(function(CoordinateUnits2) {
  CoordinateUnits2[CoordinateUnits2["Pixels"] = 0] = "Pixels";
  CoordinateUnits2[CoordinateUnits2["Normalized"] = 1] = "Normalized";
})(CoordinateUnits || (CoordinateUnits = {}));

// development/web/src/image-geometry.js
function validImageSpace(space) {
  const id = space?.frameId;
  return (typeof id === "bigint" ? id > 0n : Number.isSafeInteger(id) && id > 0) && Number.isInteger(space.width) && space.width > 0 && Number.isInteger(space.height) && space.height > 0 && [space.originX, space.originY, space.extentWidth, space.extentHeight].every(Number.isFinite) && space.originX >= 0 && space.originY >= 0 && space.extentWidth > 0 && space.extentHeight > 0 && space.originX + space.extentWidth <= space.width && space.originY + space.extentHeight <= space.height;
}
function imagePoint(x, y, space) {
  return { x: space.originX + x, y: space.originY + y };
}
function imageBox(box) {
  const space = box?.space;
  if (!validImageSpace(space) || ![box.x, box.y, box.width, box.height].every(Number.isFinite) || box.width <= 0 || box.height <= 0 || ![CoordinateUnits.Pixels, CoordinateUnits.Normalized].includes(box.units)) return null;
  const unitX = box.units === CoordinateUnits.Normalized ? space.extentWidth : 1;
  const unitY = box.units === CoordinateUnits.Normalized ? space.extentHeight : 1;
  return {
    ...imagePoint(box.x * unitX, box.y * unitY, space),
    width: box.width * unitX,
    height: box.height * unitY,
    frameWidth: space.width,
    frameHeight: space.height
  };
}

// development/web/src/tracking-data.js
var positiveId = (value) => value != null && (typeof value !== "number" || Number.isSafeInteger(value)) && /^[1-9][0-9]{0,19}$/.test(String(value)) && BigInt(value) <= 0xffffffffffffffffn;
function trackKey(identity) {
  return typeof identity?.trackerId === "string" && identity.trackerId.length && typeof identity.sessionId === "string" && identity.sessionId.length && positiveId(identity.trackId) ? JSON.stringify([identity.trackerId, identity.sessionId, String(identity.trackId)]) : null;
}
function validSample(sample) {
  return positiveId(sample?.frameIndex) && Number.isFinite(sample.elapsedMs) && sample.elapsedMs >= 0 && [TrackObservationState.Observed, TrackObservationState.Predicted].includes(sample.state) && [TrackingTimeSource.MediaDelta, TrackingTimeSource.FallbackDelta].includes(sample.timeSource);
}
function sameSample(a, b) {
  return validSample(a) && validSample(b) && String(a.frameIndex) === String(b.frameIndex) && a.state === b.state && a.timeSource === b.timeSource && Math.abs(a.elapsedMs - b.elapsedMs) <= 1e-6;
}
function traceMatchesCurrentTrack(trace, tracks) {
  return tracks.length === 0 || tracks.length === 1 && tracks[0].data.trackingValid === true && sameSample(trace.points?.at(-1)?.sample, tracks[0].data.sample);
}
function validAssociation(value) {
  if (!value) return true;
  if ([TrackAssociationKind.Unspecified, TrackAssociationKind.New].includes(value.kind)) return value.score == null;
  if (value.score == null || !Number.isFinite(value.score)) return false;
  return value.kind === TrackAssociationKind.IoUScore ? value.score >= 0 && value.score <= 1 : [TrackAssociationKind.CosineScore, TrackAssociationKind.Reacquired].includes(value.kind) && value.score >= -1 && value.score <= 1;
}
function validTrack(track) {
  if (!trackKey(track.identity) || !validSample(track.sample) || !imageBox(track.box) || !validAssociation(track.association)) return false;
  if (track.sourceConfidence != null && (!Number.isFinite(track.sourceConfidence) || track.sourceConfidence < 0 || track.sourceConfidence > 1)) return false;
  if (track.sample.state === TrackObservationState.Predicted && track.association) return false;
  if (track.sourceId == null !== (track.sourceFrameIndex == null)) return false;
  return track.sourceId == null || positiveId(track.sourceId) && positiveId(track.sourceFrameIndex) && (track.sample.state === TrackObservationState.Observed ? BigInt(track.sourceFrameIndex) === BigInt(track.sample.frameIndex) : BigInt(track.sourceFrameIndex) < BigInt(track.sample.frameIndex));
}
function validTrace(trace) {
  if (!trackKey(trace.identity) || !validImageSpace(trace.space)) return false;
  let previous = null;
  for (const point of trace.points || []) {
    if (!point || !Number.isFinite(point.x) || !Number.isFinite(point.y) || !validSample(point.sample)) return false;
    if (previous && (BigInt(point.sample.frameIndex) <= BigInt(previous.frameIndex) || point.sample.elapsedMs <= previous.elapsedMs)) return false;
    previous = point.sample;
  }
  return true;
}
function trackLabel(track, displayIdentity) {
  const text3 = track.text || "";
  if (!displayIdentity || !trackKey(track.identity)) return text3;
  let diagnostic = "IOU:N/A";
  if (track.sample?.state === TrackObservationState.Predicted) diagnostic = "PRED";
  else if (validAssociation(track.association)) {
    const association = track.association;
    if (association?.kind === TrackAssociationKind.New) diagnostic = "NEW";
    else if (association?.score != null) {
      const prefix = association.kind === TrackAssociationKind.IoUScore ? "IOU" : association.kind === TrackAssociationKind.Reacquired ? "REID-R" : "REID";
      const sign = association.score < 0 || Object.is(association.score, -0) ? "-" : "";
      diagnostic = `${prefix}:${sign}${publishedPrecision(Math.abs(association.score), 2).toFixed(2)}`;
    }
  }
  const suffix = `ID:${track.identity.trackId} ${diagnostic}`;
  return text3 ? `${text3} [${suffix}]` : suffix;
}
var identityData = (value) => value ? { trackerId: value.trackerId, sessionId: value.sessionId, trackId: String(value.trackId) } : null;
var sampleData = (value) => value ? { ...value, frameIndex: String(value.frameIndex) } : null;

// development/web/src/overlay-sources.js
var SOURCE_FIELDS = [
  "payloadType",
  "engine",
  "model",
  "inferElementId",
  "labelFamily",
  "producerInstanceId",
  "producerComponent",
  "producerImplementation"
];
var SOURCE_FIELD_LABELS = {
  payloadType: "Payload type",
  engine: "Engine",
  model: "Model",
  inferElementId: "Inference element",
  labelFamily: "Label family",
  producerInstanceId: "Producer instance",
  producerComponent: "Component",
  producerImplementation: "Implementation"
};
function outputSource(layer2) {
  return {
    payloadType: layer2.payloadType || "",
    engine: layer2.engine || "",
    model: layer2.model || "",
    inferElementId: layer2.inferElementId || "",
    labelFamily: layer2.labelFamily || "",
    producerInstanceId: layer2.producer?.instanceId || "",
    producerComponent: layer2.producer?.component || "",
    producerImplementation: layer2.producer?.implementation || ""
  };
}
function sourceKey(source) {
  return JSON.stringify(SOURCE_FIELDS.map((field) => source[field]));
}
function validSource(source) {
  return SOURCE_FIELDS.every((field) => typeof source?.[field] === "string") && source.payloadType.length > 0;
}
function copySource(source) {
  return Object.fromEntries(SOURCE_FIELDS.map((field) => [field, source[field]]));
}
function producerKey(source) {
  return source.producerInstanceId ? JSON.stringify([source.producerComponent, source.producerInstanceId]) : null;
}
function objectId(value) {
  return value == null || String(value) === "0" ? "" : String(value);
}
function sourceLabel(source) {
  if (source.payloadType === "PerformanceMeasurements") return "Pipeline performance";
  return source.model || source.producerImplementation || source.producerInstanceId || source.inferElementId || source.producerComponent || "Unspecified source";
}
function sourceDetails(source) {
  return SOURCE_FIELDS.map((field) => [SOURCE_FIELD_LABELS[field], source[field] || "Not provided"]);
}
function sourceLabels(sources, groupByPayload = true) {
  const groups = /* @__PURE__ */ new Map();
  for (const source of new Map([...sources].map((source2) => [sourceKey(source2), source2])).values()) {
    const groupKey = JSON.stringify([groupByPayload ? source.payloadType : "", sourceLabel(source)]);
    if (!groups.has(groupKey)) groups.set(groupKey, []);
    groups.get(groupKey).push(source);
  }
  const labels = /* @__PURE__ */ new Map();
  for (const group of groups.values()) {
    if (group.length === 1) {
      labels.set(sourceKey(group[0]), sourceLabel(group[0]));
      continue;
    }
    const fields2 = SOURCE_FIELDS.filter((field) => new Set(group.map((source) => source[field])).size > 1);
    const qualify = (source, selected) => selected.map((field) => source[field] || `${SOURCE_FIELD_LABELS[field]} not provided`).join(" \xB7 ");
    const choices = [[]];
    for (const field of fields2) choices.push(...choices.map((choice2) => [...choice2, field]));
    const length = (choice2) => group.reduce((total, source) => total + qualify(source, choice2).length, 0);
    choices.sort((a, b) => a.length - b.length || length(a) - length(b));
    const choice = choices.find((candidate) => new Set(group.map((source) => qualify(source, candidate))).size === group.length);
    for (const source of group) {
      const qualifier = choice ? qualify(source, choice) : JSON.stringify(Object.fromEntries(fields2.map((field) => [SOURCE_FIELD_LABELS[field], source[field]])));
      labels.set(sourceKey(source), `${sourceLabel(source)} (${qualifier})`);
    }
  }
  return labels;
}
function collectOutputs(frame) {
  const outputs2 = /* @__PURE__ */ new Map();
  for (const layer2 of frame?.layers || []) {
    if (!layer2.payloadType || layer2.payloadType === "FrameContext") continue;
    const source = outputSource(layer2);
    const key = sourceKey(source);
    if (!outputs2.has(key)) outputs2.set(key, { key, source, layers: [] });
    outputs2.get(key).layers.push(layer2);
  }
  return outputs2;
}
function append(index, key, value) {
  if (!key) return;
  if (!index.has(key)) index.set(key, []);
  index.get(key).push(value);
}
function indexFrame(frame, showExcluded2 = false) {
  const outputs2 = collectOutputs(frame);
  const index = { frame, outputs: outputs2, byPayload: /* @__PURE__ */ new Map(), byProducer: /* @__PURE__ */ new Map(), objects: /* @__PURE__ */ new Map(), byTrack: /* @__PURE__ */ new Map() };
  for (const layer2 of frame?.layers || []) {
    if (layer2.payloadType !== "FrameContext") continue;
    const source = outputSource(layer2);
    for (const item of layer2.detections || []) {
      if (item?.data) append(index.objects, objectId(item.data.uuid), { ...item, layer: layer2, source });
    }
  }
  for (const output of outputs2.values()) {
    append(index.byPayload, output.source.payloadType, output);
    append(index.byProducer, producerKey(output.source), output);
    output.items = [];
    for (const layer2 of output.layers) {
      for (const item of layer2.detections || []) {
        if (!item?.data) continue;
        const entry = { ...item, layer: layer2, source: output.source };
        output.items.push(entry);
        append(index.objects, objectId(item.data.uuid), entry);
        append(index.byTrack, trackKey(item.data.identity), entry);
      }
    }
  }
  if (frame?.exclusions?.length) applyExclusions(index, frame.exclusions, showExcluded2);
  return index;
}
function applyExclusions(index, exclusions, showExcluded2) {
  const hidden = /* @__PURE__ */ new Set();
  for (const { source, payloadType, ids } of exclusions) {
    for (const id of ids) {
      for (const item of index.objects.get(id) || []) {
        if (item.source.producerInstanceId === source && payloadType === "open_perception_kit.metadata." + item.source.payloadType) hidden.add(item);
      }
    }
  }
  function hiddenSubject(id, types) {
    const matches = (index.objects.get(id) || []).filter((item) => types.includes(item.source.payloadType));
    return matches.length === 1 && hidden.has(matches[0]);
  }
  for (const output of index.byPayload.get("ObjectTracks") || []) {
    for (const item of output.items) {
      if (item.data.trackingValid && item.data.sample.state === TrackObservationState.Observed && hiddenSubject(item.data.sourceId, ["BoxDetections"])) hidden.add(item);
    }
  }
  for (const output of index.outputs.values()) {
    for (const item of output.items) {
      const subjectCanBeDetection = !["Classification", "PersonClassification"].includes(item.type) || item.data.subject?.type === "Rect";
      if (item.data.subjectUuid != null && subjectCanBeDetection && hiddenSubject(item.data.subjectUuid, ["BoxDetections", "ObjectTracks"]))
        hidden.add(item);
      if (item.type === "TrackTrace") {
        const tracks = (index.byTrack.get(trackKey(item.data.identity)) || []).filter((link) => link.source.payloadType === "ObjectTracks");
        if (tracks.length === 1 && hidden.has(tracks[0])) hidden.add(item);
      }
    }
    if (!showExcluded2) output.items = output.items.filter((item) => !hidden.has(item));
  }
  if (showExcluded2) {
    for (const item of hidden) item.data = { ...item.data, excluded: true };
  }
}

// development/web/src/audio-data.js
var unsigned = (value) => value != null && (typeof value !== "number" || Number.isSafeInteger(value)) && /^[0-9]{1,20}$/.test(String(value)) && BigInt(value) <= 0xffffffffffffffffn;
function validWindowBounds(data) {
  if (!unsigned(data.windowStartSample) || !unsigned(data.windowEndSample) || BigInt(data.windowEndSample) <= BigInt(data.windowStartSample)) return false;
  const start = data.windowStartTsNs, end = data.windowEndTsNs;
  return start == null && end == null || unsigned(start) && unsigned(end) && BigInt(start) < BigInt(end);
}
function validAudioWindow(window2) {
  return window2 != null && !window2.ambiguousSubject && unsigned(window2.uuid) && BigInt(window2.uuid) > 0n && typeof window2.sourceId === "string" && window2.sourceId.length > 0 && typeof window2.sessionId === "string" && window2.sessionId.length > 0 && unsigned(window2.segmentIndex) && BigInt(window2.segmentIndex) > 0n && Number.isInteger(window2.sampleRateHz) && window2.sampleRateHz > 0 && window2.sampleRateHz <= 4294967295 && typeof window2.discontinuity === "boolean" && validWindowBounds(window2);
}
function validAudioResult(data, probability, decision) {
  const score = data[probability];
  if (typeof score !== "number" || !Number.isFinite(score) || score < 0 || score > 1 || typeof data[decision] !== "boolean") return false;
  return validWindowBounds(data);
}

// development/web/src/inference-output.js
var body2 = document.getElementById("inferenceOutputBody");
var copyButton3 = document.getElementById("copyInferenceOutputBtn");
var currentLayers = [];
var latestOutput = null;
var audioAssessments = /* @__PURE__ */ new Map();
var disabledModels = /* @__PURE__ */ new Set();
var isAudioAssessment = (layer2, item) => ["AudioWindows", "VoiceActivityDetections", "TurnDetections"].includes(layer2.payloadType) || layer2.payloadType === "Classifications" && item?.data?.subject?.type === "AudioWindow";
var audioWindow = (item) => item?.type === "AudioWindow" ? item.data : item?.data?.subject?.type === "AudioWindow" ? item.data.subject.data : null;
function resetWindow(item) {
  const window2 = audioWindow(item);
  return validAudioWindow(window2) && (item.type === "AudioWindow" || item.data.subject?.valid === true) ? window2 : null;
}
function audioEpochs(layers) {
  const epochs = /* @__PURE__ */ new Map();
  for (const layer2 of layers) for (const item of layer2.detections || []) {
    const window2 = resetWindow(item);
    if (!window2) continue;
    if (!epochs.has(window2.sourceId)) epochs.set(window2.sourceId, /* @__PURE__ */ new Set());
    epochs.get(window2.sourceId).add(JSON.stringify([window2.sessionId, String(window2.segmentIndex)]));
  }
  return epochs;
}
function selectLayers(layers, predicate) {
  return layers.flatMap((layer2) => {
    const items = layer2.detections || [];
    if (!items.length) return predicate(layer2, null) ? [layer2] : [];
    const detections = items.filter((item) => predicate(layer2, item));
    if (!detections.length) return [];
    return [detections.length === items.length ? layer2 : { ...layer2, detections, count: detections.length }];
  });
}
var windowDetail = (window2) => `audio ${window2.sourceId}; session ${window2.sessionId}; segment ${window2.segmentIndex}; samples [${window2.windowStartSample}, ${window2.windowEndSample}) at ${window2.sampleRateHz} Hz; PTS [${window2.windowStartTsNs ?? "unavailable"}, ${window2.windowEndTsNs ?? "unavailable"}) ns` + (window2.discontinuity ? "; stream reset" : "");
function renderWithAudio(layers) {
  renderInferenceOutput({ layers: [
    ...selectLayers(layers, (layer2, item) => !isAudioAssessment(layer2, item)),
    ...[...audioAssessments.values()].flatMap((output) => output.layers)
  ] });
}
function resetAudioAssessments() {
  audioAssessments.clear();
  renderWithAudio(latestOutput?.layers || []);
}
var number = (value, digits = 2) => {
  if (typeof value !== "number" || !Number.isFinite(value)) return "";
  return value.toFixed(digits);
};
function observedImageDetail(observed) {
  if (!observed) return "Observed area unknown/not applicable";
  return `Observed area ${observed.spatialValid ? "" : "invalid; "}frame ${observed.frameId}; source ${observed.frameWidth}x${observed.frameHeight}; origin (${observed.x},${observed.y}); extent (${observed.width},${observed.height})`;
}
function detectionSummary(detection) {
  const type = detection?.type || "Detection";
  const data = detection?.data || {};
  if (type === "InferenceRegion") return {
    title: "Inference configuration",
    detail: data.spatialValid ? `${data.explicitlyConfigured ? "Explicit" : "Default"} region: frame ${data.frameId}; source ${data.frameWidth}x${data.frameHeight}; x ${data.x} y ${data.y} w ${data.width} h ${data.height}` : "Invalid or unavailable inference region",
    meta: "Not execution evidence"
  };
  if (type === "Rect") {
    const label = data.displayText || data.text || `Class ${data.classId ?? "-"}`;
    const confidence = number(data.confidence);
    return {
      title: label,
      detail: data.spatialValid === false ? "Spatial reference unavailable" : `box x ${number(data.x)} y ${number(data.y)} w ${number(data.width)} h ${number(data.height)}`,
      meta: confidence ? `${confidence}` : ""
    };
  }
  if (type === "GazeMeasurement") {
    return {
      title: "Yaw / pitch",
      detail: validGaze(data) ? `yaw ${number(data.angles.yawDegrees)}\xB0 pitch ${number(data.angles.pitchDegrees)}\xB0` : "Gaze unavailable",
      meta: validGaze(data) ? number(data.confidence) : ""
    };
  }
  if (type === "CameraContact") {
    if (contactOutcome(data) === null)
      return { title: "Contact unavailable", detail: "classification", meta: "" };
    const result = data.result;
    return {
      title: result.inContact ? "Contact" : "No contact",
      detail: "classification",
      meta: number(result?.confidence)
    };
  }
  if (type === "Classification") {
    if (!validClassificationContext(data))
      return { title: "Classification unavailable", detail: `Subject missing, ambiguous or invalid; ${observedImageDetail(data.observedImage)}`, meta: "" };
    const window2 = audioWindow(detection);
    const detail = window2 ? windowDetail(window2) : observedImageDetail(data.observedImage);
    if (data.observedImage && !data.observedImage.spatialValid)
      return { title: "Classification unavailable", detail, meta: "" };
    const best = Array.isArray(data.candidates) ? data.candidates[0] : null;
    if (!best) return {
      title: validEmptyClassification(data) ? "No candidates" : "Classification unavailable",
      detail: validEmptyClassification(data) ? `Empty classification result; ${detail}` : "Missing classification kind or identity",
      meta: ""
    };
    if (best && !validCandidate(data, best))
      return { title: "Classification unavailable", detail: "Invalid kind, identity or score", meta: "" };
    return {
      title: best?.text || `Class ${best?.classId ?? "-"}`,
      detail,
      meta: number(best?.confidence)
    };
  }
  if (type === "VoiceActivityDetection" || type === "TurnDetection") {
    if (!data.usable) return { title: "Audio result unavailable", detail: "Missing or invalid audio measurement", meta: "" };
    const voiceActivity = type === "VoiceActivityDetection";
    return {
      title: voiceActivity ? data.speechActive ? "Speech active" : "Silence" : data.turnComplete ? "Turn assessment: complete" : "Turn assessment: ongoing",
      detail: `audio samples [${data.windowStartSample}, ${data.windowEndSample})${data.discontinuity ? "; stream reset" : ""}`,
      meta: number(voiceActivity ? data.speechProbability : data.turnProbability)
    };
  }
  if (type === "LocalizedText") {
    return {
      title: data.text || "Text",
      detail: `text x ${number(data.x)} y ${number(data.y)} w ${number(data.w)} h ${number(data.h)}`,
      meta: ""
    };
  }
  if (type === "AudioWindow") return {
    title: "Analyzed audio window",
    detail: validAudioWindow(data) ? windowDetail(data) : "Invalid audio window",
    meta: `subject ${data.uuid}`
  };
  if (type === "AudioFrame") return {
    title: "Audio source buffer",
    detail: `${data.originalChannels} channels, ${data.originalFrequency} Hz`,
    meta: `${data.originalSampleCount} samples`
  };
  if (type === "TrackTrace") {
    return {
      title: `Track ${data.identity?.trackId ?? "-"}`,
      detail: data.spatialValid === false ? "Spatial reference unavailable" : "trace",
      meta: ""
    };
  }
  if (type === "PersonClassification") {
    const coverage = observedImageDetail(data.observedImage);
    if (!validClassificationContext(data))
      return { title: "Presence unavailable", detail: `Subject missing, ambiguous or invalid; ${coverage}`, meta: "" };
    return {
      title: "Person classification",
      detail: presenceOutcome(data) === null || !data.observedImage?.spatialValid ? `Presence unavailable; ${coverage}` : `${data.result.personPresent ? "Person" : "No person"}; raw yes ${number(data.result.yesScore)} no ${number(data.result.noScore)}; ${coverage}`,
      meta: ""
    };
  }
  return {
    title: type,
    detail: Object.keys(data).slice(0, 4).join(", ") || "output",
    meta: ""
  };
}
function layerTitle(layer2) {
  if (layer2.payloadType === "InferenceRegion") return `Inference region (${layer2.producer?.instanceId || "producer unknown"})`;
  return layer2.model || layer2.payloadType || layer2.engine || "Layer";
}
function createNode(tag, className, text3) {
  const node2 = document.createElement(tag);
  if (className) {
    node2.className = className;
  }
  if (text3 !== void 0) {
    node2.textContent = String(text3);
  }
  return node2;
}
function renderEmpty(message2) {
  return createNode("div", "inference-output-empty wfr-txt-empty-state", message2);
}
function renderDetection(row) {
  const item = createNode("div", "inference-detection");
  const main = createNode("div", "inference-detection-main");
  main.appendChild(createNode("span", "inference-detection-title wfr-txt-label--sm", row.title));
  if (row.meta) {
    main.appendChild(createNode("span", "inference-detection-meta wfr-txt-caption", row.meta));
  }
  item.appendChild(main);
  item.appendChild(createNode("div", "inference-detection-detail wfr-txt-caption", row.detail));
  return item;
}
function renderLayer(layer2) {
  const detections = Array.isArray(layer2.detections) ? layer2.detections : [];
  const rows = detections.map(detectionSummary);
  const hiddenCount = Math.max(0, (layer2.count || 0) - rows.length);
  const container = createNode("div", "inference-layer");
  const header = createNode("div", "inference-layer-header");
  header.appendChild(createNode("span", "inference-layer-title wfr-txt-label", layerTitle(layer2)));
  header.appendChild(createNode("span", "inference-layer-count wfr-txt-caption", layer2.status === "invalid" ? "Unavailable" : layer2.count || 0));
  container.appendChild(header);
  container.appendChild(createNode("div", "inference-layer-kind wfr-txt-caption", layer2.payloadType || "output"));
  if (rows.length) {
    const detectionsNode = createNode("div", "inference-detections");
    rows.forEach((row) => detectionsNode.appendChild(renderDetection(row)));
    container.appendChild(detectionsNode);
  } else {
    container.appendChild(renderEmpty(layer2.status === "invalid" ? "Invalid result data" : "No results"));
  }
  if (hiddenCount) {
    container.appendChild(renderEmpty(`${hiddenCount} more not shown`));
  }
  return container;
}
function renderInferenceOutput(output) {
  if (!body2) return;
  latestOutput = output || latestOutput;
  if (window.OPK_FEED_PAUSED) {
    currentLayers = [];
    updateCopyButtonState3();
    body2.replaceChildren(renderEmpty("Inference paused."));
    return;
  }
  const layers = Array.isArray(output?.layers) ? output.layers.filter((layer2) => layer2.payloadType) : [];
  currentLayers = layers;
  updateCopyButtonState3();
  if (output?.decodeError) {
    body2.replaceChildren(renderEmpty(`Metadata unavailable: ${output.decodeError}`));
    return;
  }
  const unsupported = output?.unsupportedPayloadCount > 0 ? [renderEmpty(`${output.unsupportedPayloadCount} unsupported or malformed payload(s) were not interpreted.`)] : [];
  if (!layers.length && !unsupported.length) {
    body2.replaceChildren(renderEmpty("No inference output yet, enable a model to see inference here."));
    return;
  }
  body2.replaceChildren(...unsupported, ...layers.map(renderLayer));
}
function copyableLayers() {
  return currentLayers.filter((layer2) => {
    const detections = Array.isArray(layer2.detections) ? layer2.detections : [];
    return layer2.status === "empty" || layer2.status === "invalid" || detections.length > 0;
  });
}
function updateCopyButtonState3() {
  setCopyButtonAvailable(copyButton3, copyableLayers().length > 0);
}
function getInferenceText() {
  const layers = copyableLayers();
  if (!layers.length) return "";
  return layers.map((layer2) => {
    const detections = Array.isArray(layer2.detections) ? layer2.detections : [];
    const rows = detections.map(detectionSummary);
    const lines = [
      `${layerTitle(layer2)} (${layer2.payloadType || "output"}): ${layer2.count || 0}`,
      ...rows.map((row) => {
        const meta = row.meta ? ` [${row.meta}]` : "";
        return `- ${row.title}${meta}: ${row.detail}`;
      })
    ];
    return lines.join("\n");
  }).join("\n\n");
}
copyButton3?.addEventListener("click", () => {
  copyTextWithFeedback(copyButton3, getInferenceText());
});
window.addEventListener("metadata-message", (event) => {
  const layers = event.detail?.inference_output?.layers;
  if (!Array.isArray(layers)) return;
  const outputs2 = collectOutputs({ layers });
  const audioOutputs = collectOutputs({ layers: selectLayers(layers, isAudioAssessment) });
  if (window.OPK_FEED_PAUSED || event.detail.decode_error) {
    audioAssessments.clear();
  } else {
    const retainedLayers = [...audioAssessments.values()].flatMap((output) => output.layers);
    const previousEpochs = audioEpochs(retainedLayers);
    const resetSources2 = /* @__PURE__ */ new Set();
    const resetElements = /* @__PURE__ */ new Set();
    const resetOutputs = /* @__PURE__ */ new Set();
    for (const [key, output] of outputs2) {
      if (!audioOutputs.has(key)) audioAssessments.delete(key);
      const inferId = output.source.inferElementId;
      for (const [source, epochs] of audioEpochs(output.layers)) {
        const previous = previousEpochs.get(source);
        if (previous && [...epochs].some((epoch) => !previous.has(epoch))) {
          resetSources2.add(source);
          if (inferId) resetElements.add(inferId);
        }
      }
      for (const layer2 of output.layers) for (const item of layer2.detections || []) {
        if (!isAudioAssessment(layer2, item)) continue;
        const window2 = audioWindow(item);
        if (window2) {
          if (!window2.discontinuity || !resetWindow(item)) continue;
          resetSources2.add(window2.sourceId);
          if (inferId) resetElements.add(inferId);
        } else if (item.data?.discontinuity) {
          if (!inferId) {
            resetOutputs.add(key);
            continue;
          }
          resetElements.add(inferId);
          for (const oldLayer of retainedLayers.filter((layer3) => layer3.inferElementId === inferId))
            for (const source of audioEpochs([oldLayer]).keys()) resetSources2.add(source);
        }
      }
    }
    for (const [key, output] of audioAssessments) {
      const retained = selectLayers(output.layers, (layer2, item) => {
        const window2 = audioWindow(item);
        return window2 ? !resetSources2.has(window2.sourceId) : !resetElements.has(layer2.inferElementId) && !resetOutputs.has(key);
      });
      if (retained.length) audioAssessments.set(key, { ...output, layers: retained });
      else audioAssessments.delete(key);
    }
  }
  if (!window.OPK_FEED_PAUSED && !event.detail.decode_error) {
    for (const [key, output] of audioOutputs)
      if (!disabledModels.has(output.source.inferElementId))
        audioAssessments.set(key, output);
  }
  renderWithAudio(layers);
});
window.addEventListener("models-change", (event) => {
  disabledModels = new Set(event.detail.filter((model) => !model.active).map((model) => model.element_name));
  for (const [key, output] of audioAssessments)
    if (disabledModels.has(output.source.inferElementId)) audioAssessments.delete(key);
  renderWithAudio(latestOutput?.layers || []);
});
window.addEventListener("metadata-connection", (event) => {
  if (!event.detail.connected) resetAudioAssessments();
});
window.addEventListener("microphone-state", (event) => {
  if (!event.detail.active) resetAudioAssessments();
});
window.addEventListener("pipeline-stopped", () => {
  audioAssessments.clear();
  renderInferenceOutput({ layers: [] });
});
window.addEventListener("feed-pause-change", () => {
  if (window.OPK_FEED_PAUSED) resetAudioAssessments();
  else renderInferenceOutput(latestOutput);
});
updateCopyButtonState3();

// development/web/src/runtime-log-ws.js
var port = window.OPK_CONFIG?.runtimeLogPort;
var protocol = location.protocol === "https:" ? "wss:" : "ws:";
var subscription = JSON.stringify({ type: "subscribe_runtime_logs" });
var initialReconnectDelayMs = 1e3;
var maxReconnectDelayMs = 15e3;
var reconnectDelayMs = initialReconnectDelayMs;
function connect() {
  const socket2 = new WebSocket(`${protocol}//${location.hostname}:${port}/ws`);
  const receiveLogs = createRuntimeLogReceiver();
  socket2.onopen = () => {
    reconnectDelayMs = initialReconnectDelayMs;
    socket2.send(subscription);
  };
  socket2.onmessage = (event) => {
    let data;
    try {
      data = JSON.parse(event.data);
    } catch {
      return;
    }
    if (data?.type === "runtime_logs") {
      receiveLogs(data);
    }
  };
  socket2.onclose = () => {
    socket2.onmessage = null;
    window.setTimeout(connect, reconnectDelayMs);
    reconnectDelayMs = Math.min(reconnectDelayMs * 1.2, maxReconnectDelayMs);
  };
}
if (port) connect();

// development/web/.opk-web-build/flatbuffers/mjs/constants.js
var SIZEOF_SHORT = 2;
var SIZEOF_INT = 4;
var FILE_IDENTIFIER_LENGTH = 4;
var SIZE_PREFIX_LENGTH = 4;

// development/web/.opk-web-build/flatbuffers/mjs/utils.js
var int32 = new Int32Array(2);
var float32 = new Float32Array(int32.buffer);
var float64 = new Float64Array(int32.buffer);
var isLittleEndian = new Uint16Array(new Uint8Array([1, 0]).buffer)[0] === 1;

// development/web/.opk-web-build/flatbuffers/mjs/encoding.js
var Encoding;
(function(Encoding2) {
  Encoding2[Encoding2["UTF8_BYTES"] = 1] = "UTF8_BYTES";
  Encoding2[Encoding2["UTF16_STRING"] = 2] = "UTF16_STRING";
})(Encoding || (Encoding = {}));

// development/web/.opk-web-build/flatbuffers/mjs/byte-buffer.js
var ByteBuffer = class _ByteBuffer {
  /**
   * Create a new ByteBuffer with a given array of bytes (`Uint8Array`)
   */
  constructor(bytes_) {
    this.bytes_ = bytes_;
    this.position_ = 0;
    this.text_decoder_ = new TextDecoder();
  }
  /**
   * Create and allocate a new ByteBuffer with a given size.
   */
  static allocate(byte_size) {
    return new _ByteBuffer(new Uint8Array(byte_size));
  }
  clear() {
    this.position_ = 0;
  }
  /**
   * Get the underlying `Uint8Array`.
   */
  bytes() {
    return this.bytes_;
  }
  /**
   * Get the buffer's position.
   */
  position() {
    return this.position_;
  }
  /**
   * Set the buffer's position.
   */
  setPosition(position) {
    this.position_ = position;
  }
  /**
   * Get the buffer's capacity.
   */
  capacity() {
    return this.bytes_.length;
  }
  readInt8(offset) {
    return this.readUint8(offset) << 24 >> 24;
  }
  readUint8(offset) {
    return this.bytes_[offset];
  }
  readInt16(offset) {
    return this.readUint16(offset) << 16 >> 16;
  }
  readUint16(offset) {
    return this.bytes_[offset] | this.bytes_[offset + 1] << 8;
  }
  readInt32(offset) {
    return this.bytes_[offset] | this.bytes_[offset + 1] << 8 | this.bytes_[offset + 2] << 16 | this.bytes_[offset + 3] << 24;
  }
  readUint32(offset) {
    return this.readInt32(offset) >>> 0;
  }
  readInt64(offset) {
    return BigInt.asIntN(64, BigInt(this.readUint32(offset)) + (BigInt(this.readUint32(offset + 4)) << BigInt(32)));
  }
  readUint64(offset) {
    return BigInt.asUintN(64, BigInt(this.readUint32(offset)) + (BigInt(this.readUint32(offset + 4)) << BigInt(32)));
  }
  readFloat32(offset) {
    int32[0] = this.readInt32(offset);
    return float32[0];
  }
  readFloat64(offset) {
    int32[isLittleEndian ? 0 : 1] = this.readInt32(offset);
    int32[isLittleEndian ? 1 : 0] = this.readInt32(offset + 4);
    return float64[0];
  }
  writeInt8(offset, value) {
    this.bytes_[offset] = value;
  }
  writeUint8(offset, value) {
    this.bytes_[offset] = value;
  }
  writeInt16(offset, value) {
    this.bytes_[offset] = value;
    this.bytes_[offset + 1] = value >> 8;
  }
  writeUint16(offset, value) {
    this.bytes_[offset] = value;
    this.bytes_[offset + 1] = value >> 8;
  }
  writeInt32(offset, value) {
    this.bytes_[offset] = value;
    this.bytes_[offset + 1] = value >> 8;
    this.bytes_[offset + 2] = value >> 16;
    this.bytes_[offset + 3] = value >> 24;
  }
  writeUint32(offset, value) {
    this.bytes_[offset] = value;
    this.bytes_[offset + 1] = value >> 8;
    this.bytes_[offset + 2] = value >> 16;
    this.bytes_[offset + 3] = value >> 24;
  }
  writeInt64(offset, value) {
    this.writeInt32(offset, Number(BigInt.asIntN(32, value)));
    this.writeInt32(offset + 4, Number(BigInt.asIntN(32, value >> BigInt(32))));
  }
  writeUint64(offset, value) {
    this.writeUint32(offset, Number(BigInt.asUintN(32, value)));
    this.writeUint32(offset + 4, Number(BigInt.asUintN(32, value >> BigInt(32))));
  }
  writeFloat32(offset, value) {
    float32[0] = value;
    this.writeInt32(offset, int32[0]);
  }
  writeFloat64(offset, value) {
    float64[0] = value;
    this.writeInt32(offset, int32[isLittleEndian ? 0 : 1]);
    this.writeInt32(offset + 4, int32[isLittleEndian ? 1 : 0]);
  }
  /**
   * Return the file identifier.   Behavior is undefined for FlatBuffers whose
   * schema does not include a file_identifier (likely points at padding or the
   * start of a the root vtable).
   */
  getBufferIdentifier() {
    if (this.bytes_.length < this.position_ + SIZEOF_INT + FILE_IDENTIFIER_LENGTH) {
      throw new Error("FlatBuffers: ByteBuffer is too short to contain an identifier.");
    }
    let result = "";
    for (let i = 0; i < FILE_IDENTIFIER_LENGTH; i++) {
      result += String.fromCharCode(this.readInt8(this.position_ + SIZEOF_INT + i));
    }
    return result;
  }
  /**
   * Look up a field in the vtable, return an offset into the object, or 0 if the
   * field is not present.
   */
  __offset(bb_pos, vtable_offset) {
    const vtable = bb_pos - this.readInt32(bb_pos);
    return vtable_offset < this.readInt16(vtable) ? this.readInt16(vtable + vtable_offset) : 0;
  }
  /**
   * Initialize any Table-derived type to point to the union at the given offset.
   */
  __union(t, offset) {
    t.bb_pos = offset + this.readInt32(offset);
    t.bb = this;
    return t;
  }
  /**
   * Create a JavaScript string from UTF-8 data stored inside the FlatBuffer.
   * This allocates a new string and converts to wide chars upon each access.
   *
   * To avoid the conversion to string, pass Encoding.UTF8_BYTES as the
   * "optionalEncoding" argument. This is useful for avoiding conversion when
   * the data will just be packaged back up in another FlatBuffer later on.
   *
   * @param offset
   * @param opt_encoding Defaults to UTF16_STRING
   */
  __string(offset, opt_encoding) {
    offset += this.readInt32(offset);
    const length = this.readInt32(offset);
    offset += SIZEOF_INT;
    const utf8bytes = this.bytes_.subarray(offset, offset + length);
    if (opt_encoding === Encoding.UTF8_BYTES)
      return utf8bytes;
    else
      return this.text_decoder_.decode(utf8bytes);
  }
  /**
   * Handle unions that can contain string as its member, if a Table-derived type then initialize it,
   * if a string then return a new one
   *
   * WARNING: strings are immutable in JS so we can't change the string that the user gave us, this
   * makes the behaviour of __union_with_string different compared to __union
   */
  __union_with_string(o, offset) {
    if (typeof o === "string") {
      return this.__string(offset);
    }
    return this.__union(o, offset);
  }
  /**
   * Retrieve the relative offset stored at "offset"
   */
  __indirect(offset) {
    return offset + this.readInt32(offset);
  }
  /**
   * Get the start of data of a vector whose offset is stored at "offset" in this object.
   */
  __vector(offset) {
    return offset + this.readInt32(offset) + SIZEOF_INT;
  }
  /**
   * Get the length of a vector whose offset is stored at "offset" in this object.
   */
  __vector_len(offset) {
    return this.readInt32(offset + this.readInt32(offset));
  }
  __has_identifier(ident) {
    if (ident.length != FILE_IDENTIFIER_LENGTH) {
      throw new Error("FlatBuffers: file identifier must be length " + FILE_IDENTIFIER_LENGTH);
    }
    for (let i = 0; i < FILE_IDENTIFIER_LENGTH; i++) {
      if (ident.charCodeAt(i) != this.readInt8(this.position() + SIZEOF_INT + i)) {
        return false;
      }
    }
    return true;
  }
  /**
   * A helper function for generating list for obj api
   */
  createScalarList(listAccessor, listLength) {
    const ret = [];
    for (let i = 0; i < listLength; ++i) {
      const val = listAccessor(i);
      if (val !== null) {
        ret.push(val);
      }
    }
    return ret;
  }
  /**
   * A helper function for generating list for obj api
   * @param listAccessor function that accepts an index and return data at that index
   * @param listLength listLength
   * @param res result list
   */
  createObjList(listAccessor, listLength) {
    const ret = [];
    for (let i = 0; i < listLength; ++i) {
      const val = listAccessor(i);
      if (val !== null) {
        ret.push(val.unpack());
      }
    }
    return ret;
  }
};

// development/web/.opk-web-build/flatbuffers/mjs/builder.js
var Builder = class _Builder {
  /**
   * Create a FlatBufferBuilder.
   */
  constructor(opt_initial_size) {
    this.minalign = 1;
    this.vtable = null;
    this.vtable_in_use = 0;
    this.isNested = false;
    this.object_start = 0;
    this.vtables = [];
    this.vector_num_elems = 0;
    this.force_defaults = false;
    this.string_maps = null;
    this.text_encoder = new TextEncoder();
    let initial_size;
    if (!opt_initial_size) {
      initial_size = 1024;
    } else {
      initial_size = opt_initial_size;
    }
    this.bb = ByteBuffer.allocate(initial_size);
    this.space = initial_size;
  }
  clear() {
    this.bb.clear();
    this.space = this.bb.capacity();
    this.minalign = 1;
    this.vtable = null;
    this.vtable_in_use = 0;
    this.isNested = false;
    this.object_start = 0;
    this.vtables = [];
    this.vector_num_elems = 0;
    this.force_defaults = false;
    this.string_maps = null;
  }
  /**
   * In order to save space, fields that are set to their default value
   * don't get serialized into the buffer. Forcing defaults provides a
   * way to manually disable this optimization.
   *
   * @param forceDefaults true always serializes default values
   */
  forceDefaults(forceDefaults) {
    this.force_defaults = forceDefaults;
  }
  /**
   * Get the ByteBuffer representing the FlatBuffer. Only call this after you've
   * called finish(). The actual data starts at the ByteBuffer's current position,
   * not necessarily at 0.
   */
  dataBuffer() {
    return this.bb;
  }
  /**
   * Get the bytes representing the FlatBuffer. Only call this after you've
   * called finish().
   */
  asUint8Array() {
    return this.bb.bytes().subarray(this.bb.position(), this.bb.position() + this.offset());
  }
  /**
   * Prepare to write an element of `size` after `additional_bytes` have been
   * written, e.g. if you write a string, you need to align such the int length
   * field is aligned to 4 bytes, and the string data follows it directly. If all
   * you need to do is alignment, `additional_bytes` will be 0.
   *
   * @param size This is the of the new element to write
   * @param additional_bytes The padding size
   */
  prep(size, additional_bytes) {
    if (size > this.minalign) {
      this.minalign = size;
    }
    const align_size = ~(this.bb.capacity() - this.space + additional_bytes) + 1 & size - 1;
    while (this.space < align_size + size + additional_bytes) {
      const old_buf_size = this.bb.capacity();
      this.bb = _Builder.growByteBuffer(this.bb);
      this.space += this.bb.capacity() - old_buf_size;
    }
    this.pad(align_size);
  }
  pad(byte_size) {
    for (let i = 0; i < byte_size; i++) {
      this.bb.writeInt8(--this.space, 0);
    }
  }
  writeInt8(value) {
    this.bb.writeInt8(this.space -= 1, value);
  }
  writeInt16(value) {
    this.bb.writeInt16(this.space -= 2, value);
  }
  writeInt32(value) {
    this.bb.writeInt32(this.space -= 4, value);
  }
  writeInt64(value) {
    this.bb.writeInt64(this.space -= 8, value);
  }
  writeFloat32(value) {
    this.bb.writeFloat32(this.space -= 4, value);
  }
  writeFloat64(value) {
    this.bb.writeFloat64(this.space -= 8, value);
  }
  /**
   * Add an `int8` to the buffer, properly aligned, and grows the buffer (if necessary).
   * @param value The `int8` to add the buffer.
   */
  addInt8(value) {
    this.prep(1, 0);
    this.writeInt8(value);
  }
  /**
   * Add an `int16` to the buffer, properly aligned, and grows the buffer (if necessary).
   * @param value The `int16` to add the buffer.
   */
  addInt16(value) {
    this.prep(2, 0);
    this.writeInt16(value);
  }
  /**
   * Add an `int32` to the buffer, properly aligned, and grows the buffer (if necessary).
   * @param value The `int32` to add the buffer.
   */
  addInt32(value) {
    this.prep(4, 0);
    this.writeInt32(value);
  }
  /**
   * Add an `int64` to the buffer, properly aligned, and grows the buffer (if necessary).
   * @param value The `int64` to add the buffer.
   */
  addInt64(value) {
    this.prep(8, 0);
    this.writeInt64(value);
  }
  /**
   * Add a `float32` to the buffer, properly aligned, and grows the buffer (if necessary).
   * @param value The `float32` to add the buffer.
   */
  addFloat32(value) {
    this.prep(4, 0);
    this.writeFloat32(value);
  }
  /**
   * Add a `float64` to the buffer, properly aligned, and grows the buffer (if necessary).
   * @param value The `float64` to add the buffer.
   */
  addFloat64(value) {
    this.prep(8, 0);
    this.writeFloat64(value);
  }
  addFieldInt8(voffset, value, defaultValue) {
    if (this.force_defaults || value != defaultValue) {
      this.addInt8(value);
      this.slot(voffset);
    }
  }
  addFieldInt16(voffset, value, defaultValue) {
    if (this.force_defaults || value != defaultValue) {
      this.addInt16(value);
      this.slot(voffset);
    }
  }
  addFieldInt32(voffset, value, defaultValue) {
    if (this.force_defaults || value != defaultValue) {
      this.addInt32(value);
      this.slot(voffset);
    }
  }
  addFieldInt64(voffset, value, defaultValue) {
    if (this.force_defaults || value !== defaultValue) {
      this.addInt64(value);
      this.slot(voffset);
    }
  }
  addFieldFloat32(voffset, value, defaultValue) {
    if (this.force_defaults || value != defaultValue) {
      this.addFloat32(value);
      this.slot(voffset);
    }
  }
  addFieldFloat64(voffset, value, defaultValue) {
    if (this.force_defaults || value != defaultValue) {
      this.addFloat64(value);
      this.slot(voffset);
    }
  }
  addFieldOffset(voffset, value, defaultValue) {
    if (this.force_defaults || value != defaultValue) {
      this.addOffset(value);
      this.slot(voffset);
    }
  }
  /**
   * Structs are stored inline, so nothing additional is being added. `d` is always 0.
   */
  addFieldStruct(voffset, value, defaultValue) {
    if (value != defaultValue) {
      this.nested(value);
      this.slot(voffset);
    }
  }
  /**
   * Structures are always stored inline, they need to be created right
   * where they're used.  You'll get this assertion failure if you
   * created it elsewhere.
   */
  nested(obj) {
    if (obj != this.offset()) {
      throw new TypeError("FlatBuffers: struct must be serialized inline.");
    }
  }
  /**
   * Should not be creating any other object, string or vector
   * while an object is being constructed
   */
  notNested() {
    if (this.isNested) {
      throw new TypeError("FlatBuffers: object serialization must not be nested.");
    }
  }
  /**
   * Set the current vtable at `voffset` to the current location in the buffer.
   */
  slot(voffset) {
    if (this.vtable !== null)
      this.vtable[voffset] = this.offset();
  }
  /**
   * @returns Offset relative to the end of the buffer.
   */
  offset() {
    return this.bb.capacity() - this.space;
  }
  /**
   * Doubles the size of the backing ByteBuffer and copies the old data towards
   * the end of the new buffer (since we build the buffer backwards).
   *
   * @param bb The current buffer with the existing data
   * @returns A new byte buffer with the old data copied
   * to it. The data is located at the end of the buffer.
   *
   * uint8Array.set() formally takes {Array<number>|ArrayBufferView}, so to pass
   * it a uint8Array we need to suppress the type check:
   * @suppress {checkTypes}
   */
  static growByteBuffer(bb) {
    const old_buf_size = bb.capacity();
    if (old_buf_size & 3221225472) {
      throw new Error("FlatBuffers: cannot grow buffer beyond 2 gigabytes.");
    }
    const new_buf_size = old_buf_size << 1;
    const nbb = ByteBuffer.allocate(new_buf_size);
    nbb.setPosition(new_buf_size - old_buf_size);
    nbb.bytes().set(bb.bytes(), new_buf_size - old_buf_size);
    return nbb;
  }
  /**
   * Adds on offset, relative to where it will be written.
   *
   * @param offset The offset to add.
   */
  addOffset(offset) {
    this.prep(SIZEOF_INT, 0);
    this.writeInt32(this.offset() - offset + SIZEOF_INT);
  }
  /**
   * Start encoding a new object in the buffer.  Users will not usually need to
   * call this directly. The FlatBuffers compiler will generate helper methods
   * that call this method internally.
   */
  startObject(numfields) {
    this.notNested();
    if (this.vtable == null) {
      this.vtable = [];
    }
    this.vtable_in_use = numfields;
    for (let i = 0; i < numfields; i++) {
      this.vtable[i] = 0;
    }
    this.isNested = true;
    this.object_start = this.offset();
  }
  /**
   * Finish off writing the object that is under construction.
   *
   * @returns The offset to the object inside `dataBuffer`
   */
  endObject() {
    if (this.vtable == null || !this.isNested) {
      throw new Error("FlatBuffers: endObject called without startObject");
    }
    this.addInt32(0);
    const vtableloc = this.offset();
    let i = this.vtable_in_use - 1;
    for (; i >= 0 && this.vtable[i] == 0; i--) {
    }
    const trimmed_size = i + 1;
    for (; i >= 0; i--) {
      this.addInt16(this.vtable[i] != 0 ? vtableloc - this.vtable[i] : 0);
    }
    const standard_fields = 2;
    this.addInt16(vtableloc - this.object_start);
    const len = (trimmed_size + standard_fields) * SIZEOF_SHORT;
    this.addInt16(len);
    let existing_vtable = 0;
    const vt1 = this.space;
    outer_loop: for (i = 0; i < this.vtables.length; i++) {
      const vt2 = this.bb.capacity() - this.vtables[i];
      if (len == this.bb.readInt16(vt2)) {
        for (let j = SIZEOF_SHORT; j < len; j += SIZEOF_SHORT) {
          if (this.bb.readInt16(vt1 + j) != this.bb.readInt16(vt2 + j)) {
            continue outer_loop;
          }
        }
        existing_vtable = this.vtables[i];
        break;
      }
    }
    if (existing_vtable) {
      this.space = this.bb.capacity() - vtableloc;
      this.bb.writeInt32(this.space, existing_vtable - vtableloc);
    } else {
      this.vtables.push(this.offset());
      this.bb.writeInt32(this.bb.capacity() - vtableloc, this.offset() - vtableloc);
    }
    this.isNested = false;
    return vtableloc;
  }
  /**
   * Finalize a buffer, poiting to the given `root_table`.
   */
  finish(root_table, opt_file_identifier, opt_size_prefix) {
    const size_prefix = opt_size_prefix ? SIZE_PREFIX_LENGTH : 0;
    if (opt_file_identifier) {
      const file_identifier = opt_file_identifier;
      this.prep(this.minalign, SIZEOF_INT + FILE_IDENTIFIER_LENGTH + size_prefix);
      if (file_identifier.length != FILE_IDENTIFIER_LENGTH) {
        throw new TypeError("FlatBuffers: file identifier must be length " + FILE_IDENTIFIER_LENGTH);
      }
      for (let i = FILE_IDENTIFIER_LENGTH - 1; i >= 0; i--) {
        this.writeInt8(file_identifier.charCodeAt(i));
      }
    }
    this.prep(this.minalign, SIZEOF_INT + size_prefix);
    this.addOffset(root_table);
    if (size_prefix) {
      this.addInt32(this.bb.capacity() - this.space);
    }
    this.bb.setPosition(this.space);
  }
  /**
   * Finalize a size prefixed buffer, pointing to the given `root_table`.
   */
  finishSizePrefixed(root_table, opt_file_identifier) {
    this.finish(root_table, opt_file_identifier, true);
  }
  /**
   * This checks a required field has been set in a given table that has
   * just been constructed.
   */
  requiredField(table, field) {
    const table_start = this.bb.capacity() - table;
    const vtable_start = table_start - this.bb.readInt32(table_start);
    const ok = field < this.bb.readInt16(vtable_start) && this.bb.readInt16(vtable_start + field) != 0;
    if (!ok) {
      throw new TypeError("FlatBuffers: field " + field + " must be set");
    }
  }
  /**
   * Start a new array/vector of objects.  Users usually will not call
   * this directly. The FlatBuffers compiler will create a start/end
   * method for vector types in generated code.
   *
   * @param elem_size The size of each element in the array
   * @param num_elems The number of elements in the array
   * @param alignment The alignment of the array
   */
  startVector(elem_size, num_elems, alignment) {
    this.notNested();
    this.vector_num_elems = num_elems;
    this.prep(SIZEOF_INT, elem_size * num_elems);
    this.prep(alignment, elem_size * num_elems);
  }
  /**
   * Finish off the creation of an array and all its elements. The array must be
   * created with `startVector`.
   *
   * @returns The offset at which the newly created array
   * starts.
   */
  endVector() {
    this.writeInt32(this.vector_num_elems);
    return this.offset();
  }
  /**
   * Encode the string `s` in the buffer using UTF-8. If the string passed has
   * already been seen, we return the offset of the already written string
   *
   * @param s The string to encode
   * @return The offset in the buffer where the encoded string starts
   */
  createSharedString(s) {
    if (!s) {
      return 0;
    }
    if (!this.string_maps) {
      this.string_maps = /* @__PURE__ */ new Map();
    }
    if (this.string_maps.has(s)) {
      return this.string_maps.get(s);
    }
    const offset = this.createString(s);
    this.string_maps.set(s, offset);
    return offset;
  }
  /**
   * Encode the string `s` in the buffer using UTF-8. If a Uint8Array is passed
   * instead of a string, it is assumed to contain valid UTF-8 encoded data.
   *
   * @param s The string to encode
   * @return The offset in the buffer where the encoded string starts
   */
  createString(s) {
    if (s === null || s === void 0) {
      return 0;
    }
    let utf8;
    if (s instanceof Uint8Array) {
      utf8 = s;
    } else {
      utf8 = this.text_encoder.encode(s);
    }
    this.addInt8(0);
    this.startVector(1, utf8.length, 1);
    this.bb.setPosition(this.space -= utf8.length);
    this.bb.bytes().set(utf8, this.space);
    return this.endVector();
  }
  /**
   * Create a byte vector.
   *
   * @param v The bytes to add
   * @returns The offset in the buffer where the byte vector starts
   */
  createByteVector(v) {
    if (v === null || v === void 0) {
      return 0;
    }
    this.startVector(1, v.length, 1);
    this.bb.setPosition(this.space -= v.length);
    this.bb.bytes().set(v, this.space);
    return this.endVector();
  }
  /**
   * A helper function to pack an object
   *
   * @returns offset of obj
   */
  createObjectOffset(obj) {
    if (obj === null) {
      return 0;
    }
    if (typeof obj === "string") {
      return this.createString(obj);
    } else {
      return obj.pack(this);
    }
  }
  /**
   * A helper function to pack a list of object
   *
   * @returns list of offsets of each non null object
   */
  createObjectOffsetList(list2) {
    const ret = [];
    for (let i = 0; i < list2.length; ++i) {
      const val = list2[i];
      if (val !== null) {
        ret.push(this.createObjectOffset(val));
      } else {
        throw new TypeError("FlatBuffers: Argument for createObjectOffsetList cannot contain null.");
      }
    }
    return ret;
  }
  createStructOffsetList(list2, startFunc) {
    startFunc(this, list2.length);
    this.createObjectOffsetList(list2.slice().reverse());
    return this.endVector();
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/internalfb/wire-payload.js
var WirePayload = class _WirePayload {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsWirePayload(bb, obj) {
    return (obj || new _WirePayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsWirePayload(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _WirePayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  id() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  blob(index) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint8(this.bb.__vector(this.bb_pos + offset) + index) : 0;
  }
  blobLength() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  blobArray() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? new Uint8Array(this.bb.bytes().buffer, this.bb.bytes().byteOffset + this.bb.__vector(this.bb_pos + offset), this.bb.__vector_len(this.bb_pos + offset)) : null;
  }
  static startWirePayload(builder) {
    builder.startObject(2);
  }
  static addId(builder, id) {
    builder.addFieldInt64(0, id, BigInt("0"));
  }
  static addBlob(builder, blobOffset) {
    builder.addFieldOffset(1, blobOffset, 0);
  }
  static createBlobVector(builder, data) {
    builder.startVector(1, data.length, 1);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addInt8(data[i]);
    }
    return builder.endVector();
  }
  static startBlobVector(builder, numElems) {
    builder.startVector(1, numElems, 1);
  }
  static endWirePayload(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createWirePayload(builder, id, blobOffset) {
    _WirePayload.startWirePayload(builder);
    _WirePayload.addId(builder, id);
    _WirePayload.addBlob(builder, blobOffset);
    return _WirePayload.endWirePayload(builder);
  }
  unpack() {
    return new WirePayloadT(this.id(), this.bb.createScalarList(this.blob.bind(this), this.blobLength()));
  }
  unpackTo(_o) {
    _o.id = this.id();
    _o.blob = this.bb.createScalarList(this.blob.bind(this), this.blobLength());
  }
};
var WirePayloadT = class {
  constructor(id = BigInt("0"), blob = []) {
    this.id = id;
    this.blob = blob;
  }
  pack(builder) {
    const blob = WirePayload.createBlobVector(builder, this.blob);
    return WirePayload.createWirePayload(builder, this.id, blob);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/internalfb/wire-envelope.js
var WireEnvelope = class _WireEnvelope {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsWireEnvelope(bb, obj) {
    return (obj || new _WireEnvelope()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsWireEnvelope(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _WireEnvelope()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("FLWD");
  }
  payloads(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new WirePayload()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  payloadsLength() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  producerSdkName(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  producerSdkVersion(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  producerSchemaSetSha256(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startWireEnvelope(builder) {
    builder.startObject(4);
  }
  static addPayloads(builder, payloadsOffset) {
    builder.addFieldOffset(0, payloadsOffset, 0);
  }
  static createPayloadsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startPayloadsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addProducerSdkName(builder, producerSdkNameOffset) {
    builder.addFieldOffset(1, producerSdkNameOffset, 0);
  }
  static addProducerSdkVersion(builder, producerSdkVersionOffset) {
    builder.addFieldOffset(2, producerSdkVersionOffset, 0);
  }
  static addProducerSchemaSetSha256(builder, producerSchemaSetSha256Offset) {
    builder.addFieldOffset(3, producerSchemaSetSha256Offset, 0);
  }
  static endWireEnvelope(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishWireEnvelopeBuffer(builder, offset) {
    builder.finish(offset, "FLWD");
  }
  static finishSizePrefixedWireEnvelopeBuffer(builder, offset) {
    builder.finish(offset, "FLWD", true);
  }
  static createWireEnvelope(builder, payloadsOffset, producerSdkNameOffset, producerSdkVersionOffset, producerSchemaSetSha256Offset) {
    _WireEnvelope.startWireEnvelope(builder);
    _WireEnvelope.addPayloads(builder, payloadsOffset);
    _WireEnvelope.addProducerSdkName(builder, producerSdkNameOffset);
    _WireEnvelope.addProducerSdkVersion(builder, producerSdkVersionOffset);
    _WireEnvelope.addProducerSchemaSetSha256(builder, producerSchemaSetSha256Offset);
    return _WireEnvelope.endWireEnvelope(builder);
  }
  unpack() {
    return new WireEnvelopeT(this.bb.createObjList(this.payloads.bind(this), this.payloadsLength()), this.producerSdkName(), this.producerSdkVersion(), this.producerSchemaSetSha256());
  }
  unpackTo(_o) {
    _o.payloads = this.bb.createObjList(this.payloads.bind(this), this.payloadsLength());
    _o.producerSdkName = this.producerSdkName();
    _o.producerSdkVersion = this.producerSdkVersion();
    _o.producerSchemaSetSha256 = this.producerSchemaSetSha256();
  }
};
var WireEnvelopeT = class {
  constructor(payloads = [], producerSdkName = null, producerSdkVersion = null, producerSchemaSetSha256 = null) {
    this.payloads = payloads;
    this.producerSdkName = producerSdkName;
    this.producerSdkVersion = producerSdkVersion;
    this.producerSchemaSetSha256 = producerSchemaSetSha256;
  }
  pack(builder) {
    const payloads = WireEnvelope.createPayloadsVector(builder, builder.createObjectOffsetList(this.payloads));
    const producerSdkName = this.producerSdkName !== null ? builder.createString(this.producerSdkName) : 0;
    const producerSdkVersion = this.producerSdkVersion !== null ? builder.createString(this.producerSdkVersion) : 0;
    const producerSchemaSetSha256 = this.producerSchemaSetSha256 !== null ? builder.createString(this.producerSchemaSetSha256) : 0;
    return WireEnvelope.createWireEnvelope(builder, payloads, producerSdkName, producerSdkVersion, producerSchemaSetSha256);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-meta.js
var ObjectMeta = class _ObjectMeta {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsObjectMeta(bb, obj) {
    return (obj || new _ObjectMeta()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsObjectMeta(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ObjectMeta()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  id() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  parentId() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  creationTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  static startObjectMeta(builder) {
    builder.startObject(3);
  }
  static addId(builder, id) {
    builder.addFieldInt64(0, id, BigInt("0"));
  }
  static addParentId(builder, parentId) {
    builder.addFieldInt64(1, parentId, BigInt("0"));
  }
  static addCreationTsNs(builder, creationTsNs) {
    builder.addFieldInt64(2, creationTsNs, BigInt("0"));
  }
  static endObjectMeta(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createObjectMeta(builder, id, parentId, creationTsNs) {
    _ObjectMeta.startObjectMeta(builder);
    _ObjectMeta.addId(builder, id);
    _ObjectMeta.addParentId(builder, parentId);
    _ObjectMeta.addCreationTsNs(builder, creationTsNs);
    return _ObjectMeta.endObjectMeta(builder);
  }
  unpack() {
    return new ObjectMetaT(this.id(), this.parentId(), this.creationTsNs());
  }
  unpackTo(_o) {
    _o.id = this.id();
    _o.parentId = this.parentId();
    _o.creationTsNs = this.creationTsNs();
  }
};
var ObjectMetaT = class {
  constructor(id = BigInt("0"), parentId = BigInt("0"), creationTsNs = BigInt("0")) {
    this.id = id;
    this.parentId = parentId;
    this.creationTsNs = creationTsNs;
  }
  pack(builder) {
    return ObjectMeta.createObjectMeta(builder, this.id, this.parentId, this.creationTsNs);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-window.js
var AudioWindow = class _AudioWindow {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsAudioWindow(bb, obj) {
    return (obj || new _AudioWindow()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsAudioWindow(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _AudioWindow()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sourceId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  sessionId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  segmentIndex() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  sampleRateHz() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  windowStartSample() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowEndSample() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowStartTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 18);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  windowEndTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 20);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  discontinuity() {
    const offset = this.bb.__offset(this.bb_pos, 22);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : false;
  }
  static startAudioWindow(builder) {
    builder.startObject(10);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addSourceId(builder, sourceIdOffset) {
    builder.addFieldOffset(1, sourceIdOffset, 0);
  }
  static addSessionId(builder, sessionIdOffset) {
    builder.addFieldOffset(2, sessionIdOffset, 0);
  }
  static addSegmentIndex(builder, segmentIndex) {
    builder.addFieldInt64(3, segmentIndex, BigInt("0"));
  }
  static addSampleRateHz(builder, sampleRateHz) {
    builder.addFieldInt32(4, sampleRateHz, 0);
  }
  static addWindowStartSample(builder, windowStartSample) {
    builder.addFieldInt64(5, windowStartSample, BigInt("0"));
  }
  static addWindowEndSample(builder, windowEndSample) {
    builder.addFieldInt64(6, windowEndSample, BigInt("0"));
  }
  static addWindowStartTsNs(builder, windowStartTsNs) {
    builder.addFieldInt64(7, windowStartTsNs, null);
  }
  static addWindowEndTsNs(builder, windowEndTsNs) {
    builder.addFieldInt64(8, windowEndTsNs, null);
  }
  static addDiscontinuity(builder, discontinuity) {
    builder.addFieldInt8(9, +discontinuity, 0);
  }
  static endAudioWindow(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createAudioWindow(builder, objectOffset, sourceIdOffset, sessionIdOffset, segmentIndex, sampleRateHz, windowStartSample, windowEndSample, windowStartTsNs, windowEndTsNs, discontinuity) {
    _AudioWindow.startAudioWindow(builder);
    _AudioWindow.addObject(builder, objectOffset);
    _AudioWindow.addSourceId(builder, sourceIdOffset);
    _AudioWindow.addSessionId(builder, sessionIdOffset);
    _AudioWindow.addSegmentIndex(builder, segmentIndex);
    _AudioWindow.addSampleRateHz(builder, sampleRateHz);
    _AudioWindow.addWindowStartSample(builder, windowStartSample);
    _AudioWindow.addWindowEndSample(builder, windowEndSample);
    if (windowStartTsNs !== null)
      _AudioWindow.addWindowStartTsNs(builder, windowStartTsNs);
    if (windowEndTsNs !== null)
      _AudioWindow.addWindowEndTsNs(builder, windowEndTsNs);
    _AudioWindow.addDiscontinuity(builder, discontinuity);
    return _AudioWindow.endAudioWindow(builder);
  }
  unpack() {
    return new AudioWindowT(this.object() !== null ? this.object().unpack() : null, this.sourceId(), this.sessionId(), this.segmentIndex(), this.sampleRateHz(), this.windowStartSample(), this.windowEndSample(), this.windowStartTsNs(), this.windowEndTsNs(), this.discontinuity());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.sourceId = this.sourceId();
    _o.sessionId = this.sessionId();
    _o.segmentIndex = this.segmentIndex();
    _o.sampleRateHz = this.sampleRateHz();
    _o.windowStartSample = this.windowStartSample();
    _o.windowEndSample = this.windowEndSample();
    _o.windowStartTsNs = this.windowStartTsNs();
    _o.windowEndTsNs = this.windowEndTsNs();
    _o.discontinuity = this.discontinuity();
  }
};
var AudioWindowT = class {
  constructor(object = null, sourceId = null, sessionId = null, segmentIndex = BigInt("0"), sampleRateHz = 0, windowStartSample = BigInt("0"), windowEndSample = BigInt("0"), windowStartTsNs = null, windowEndTsNs = null, discontinuity = false) {
    this.object = object;
    this.sourceId = sourceId;
    this.sessionId = sessionId;
    this.segmentIndex = segmentIndex;
    this.sampleRateHz = sampleRateHz;
    this.windowStartSample = windowStartSample;
    this.windowEndSample = windowEndSample;
    this.windowStartTsNs = windowStartTsNs;
    this.windowEndTsNs = windowEndTsNs;
    this.discontinuity = discontinuity;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const sourceId = this.sourceId !== null ? builder.createString(this.sourceId) : 0;
    const sessionId = this.sessionId !== null ? builder.createString(this.sessionId) : 0;
    return AudioWindow.createAudioWindow(builder, object, sourceId, sessionId, this.segmentIndex, this.sampleRateHz, this.windowStartSample, this.windowEndSample, this.windowStartTsNs, this.windowEndTsNs, this.discontinuity);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/producer-info.js
var ProducerInfo = class _ProducerInfo {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsProducerInfo(bb, obj) {
    return (obj || new _ProducerInfo()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsProducerInfo(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ProducerInfo()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  instanceId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  component(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  implementation(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startProducerInfo(builder) {
    builder.startObject(3);
  }
  static addInstanceId(builder, instanceIdOffset) {
    builder.addFieldOffset(0, instanceIdOffset, 0);
  }
  static addComponent(builder, componentOffset) {
    builder.addFieldOffset(1, componentOffset, 0);
  }
  static addImplementation(builder, implementationOffset) {
    builder.addFieldOffset(2, implementationOffset, 0);
  }
  static endProducerInfo(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createProducerInfo(builder, instanceIdOffset, componentOffset, implementationOffset) {
    _ProducerInfo.startProducerInfo(builder);
    _ProducerInfo.addInstanceId(builder, instanceIdOffset);
    _ProducerInfo.addComponent(builder, componentOffset);
    _ProducerInfo.addImplementation(builder, implementationOffset);
    return _ProducerInfo.endProducerInfo(builder);
  }
  unpack() {
    return new ProducerInfoT(this.instanceId(), this.component(), this.implementation());
  }
  unpackTo(_o) {
    _o.instanceId = this.instanceId();
    _o.component = this.component();
    _o.implementation = this.implementation();
  }
};
var ProducerInfoT = class {
  constructor(instanceId = null, component = null, implementation = null) {
    this.instanceId = instanceId;
    this.component = component;
    this.implementation = implementation;
  }
  pack(builder) {
    const instanceId = this.instanceId !== null ? builder.createString(this.instanceId) : 0;
    const component = this.component !== null ? builder.createString(this.component) : 0;
    const implementation = this.implementation !== null ? builder.createString(this.implementation) : 0;
    return ProducerInfo.createProducerInfo(builder, instanceId, component, implementation);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/layer-info.js
var LayerInfo = class _LayerInfo {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsLayerInfo(bb, obj) {
    return (obj || new _LayerInfo()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsLayerInfo(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _LayerInfo()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  engine(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  model(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  tags(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  inferElementId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  labelFamily(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  compositingMode(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  producer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? (obj || new ProducerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startLayerInfo(builder) {
    builder.startObject(7);
  }
  static addEngine(builder, engineOffset) {
    builder.addFieldOffset(0, engineOffset, 0);
  }
  static addModel(builder, modelOffset) {
    builder.addFieldOffset(1, modelOffset, 0);
  }
  static addTags(builder, tagsOffset) {
    builder.addFieldOffset(2, tagsOffset, 0);
  }
  static addInferElementId(builder, inferElementIdOffset) {
    builder.addFieldOffset(3, inferElementIdOffset, 0);
  }
  static addLabelFamily(builder, labelFamilyOffset) {
    builder.addFieldOffset(4, labelFamilyOffset, 0);
  }
  static addCompositingMode(builder, compositingModeOffset) {
    builder.addFieldOffset(5, compositingModeOffset, 0);
  }
  static addProducer(builder, producerOffset) {
    builder.addFieldOffset(6, producerOffset, 0);
  }
  static endLayerInfo(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new LayerInfoT(this.engine(), this.model(), this.tags(), this.inferElementId(), this.labelFamily(), this.compositingMode(), this.producer() !== null ? this.producer().unpack() : null);
  }
  unpackTo(_o) {
    _o.engine = this.engine();
    _o.model = this.model();
    _o.tags = this.tags();
    _o.inferElementId = this.inferElementId();
    _o.labelFamily = this.labelFamily();
    _o.compositingMode = this.compositingMode();
    _o.producer = this.producer() !== null ? this.producer().unpack() : null;
  }
};
var LayerInfoT = class {
  constructor(engine = null, model = null, tags = null, inferElementId = null, labelFamily = null, compositingMode = null, producer = null) {
    this.engine = engine;
    this.model = model;
    this.tags = tags;
    this.inferElementId = inferElementId;
    this.labelFamily = labelFamily;
    this.compositingMode = compositingMode;
    this.producer = producer;
  }
  pack(builder) {
    const engine = this.engine !== null ? builder.createString(this.engine) : 0;
    const model = this.model !== null ? builder.createString(this.model) : 0;
    const tags = this.tags !== null ? builder.createString(this.tags) : 0;
    const inferElementId = this.inferElementId !== null ? builder.createString(this.inferElementId) : 0;
    const labelFamily = this.labelFamily !== null ? builder.createString(this.labelFamily) : 0;
    const compositingMode = this.compositingMode !== null ? builder.createString(this.compositingMode) : 0;
    const producer = this.producer !== null ? this.producer.pack(builder) : 0;
    LayerInfo.startLayerInfo(builder);
    LayerInfo.addEngine(builder, engine);
    LayerInfo.addModel(builder, model);
    LayerInfo.addTags(builder, tags);
    LayerInfo.addInferElementId(builder, inferElementId);
    LayerInfo.addLabelFamily(builder, labelFamily);
    LayerInfo.addCompositingMode(builder, compositingMode);
    LayerInfo.addProducer(builder, producer);
    return LayerInfo.endLayerInfo(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-windows.js
var AudioWindows = class _AudioWindows {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsAudioWindows(bb, obj) {
    return (obj || new _AudioWindows()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsAudioWindows(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _AudioWindows()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("AWIN");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  windows(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new AudioWindow()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  windowsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startAudioWindows(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addWindows(builder, windowsOffset) {
    builder.addFieldOffset(3, windowsOffset, 0);
  }
  static createWindowsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startWindowsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endAudioWindows(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishAudioWindowsBuffer(builder, offset) {
    builder.finish(offset, "AWIN");
  }
  static finishSizePrefixedAudioWindowsBuffer(builder, offset) {
    builder.finish(offset, "AWIN", true);
  }
  unpack() {
    return new AudioWindowsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.windows.bind(this), this.windowsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.windows = this.bb.createObjList(this.windows.bind(this), this.windowsLength());
  }
};
var AudioWindowsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, windows = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.windows = windows;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const windows = AudioWindows.createWindowsVector(builder, builder.createObjectOffsetList(this.windows));
    AudioWindows.startAudioWindows(builder);
    AudioWindows.addSchemaMajor(builder, this.schemaMajor);
    AudioWindows.addSchemaMinor(builder, this.schemaMinor);
    AudioWindows.addLayer(builder, layer2);
    AudioWindows.addWindows(builder, windows);
    return AudioWindows.endAudioWindows(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/image-space.js
var ImageSpace = class _ImageSpace {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsImageSpace(bb, obj) {
    return (obj || new _ImageSpace()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsImageSpace(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ImageSpace()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  frameId() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  width() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  height() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  originX() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  originY() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  extentWidth() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  extentHeight() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  static startImageSpace(builder) {
    builder.startObject(7);
  }
  static addFrameId(builder, frameId) {
    builder.addFieldInt64(0, frameId, BigInt("0"));
  }
  static addWidth(builder, width) {
    builder.addFieldInt32(1, width, 0);
  }
  static addHeight(builder, height) {
    builder.addFieldInt32(2, height, 0);
  }
  static addOriginX(builder, originX) {
    builder.addFieldFloat64(3, originX, 0);
  }
  static addOriginY(builder, originY) {
    builder.addFieldFloat64(4, originY, 0);
  }
  static addExtentWidth(builder, extentWidth) {
    builder.addFieldFloat64(5, extentWidth, 0);
  }
  static addExtentHeight(builder, extentHeight) {
    builder.addFieldFloat64(6, extentHeight, 0);
  }
  static endImageSpace(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createImageSpace(builder, frameId, width, height, originX, originY, extentWidth, extentHeight) {
    _ImageSpace.startImageSpace(builder);
    _ImageSpace.addFrameId(builder, frameId);
    _ImageSpace.addWidth(builder, width);
    _ImageSpace.addHeight(builder, height);
    _ImageSpace.addOriginX(builder, originX);
    _ImageSpace.addOriginY(builder, originY);
    _ImageSpace.addExtentWidth(builder, extentWidth);
    _ImageSpace.addExtentHeight(builder, extentHeight);
    return _ImageSpace.endImageSpace(builder);
  }
  unpack() {
    return new ImageSpaceT(this.frameId(), this.width(), this.height(), this.originX(), this.originY(), this.extentWidth(), this.extentHeight());
  }
  unpackTo(_o) {
    _o.frameId = this.frameId();
    _o.width = this.width();
    _o.height = this.height();
    _o.originX = this.originX();
    _o.originY = this.originY();
    _o.extentWidth = this.extentWidth();
    _o.extentHeight = this.extentHeight();
  }
};
var ImageSpaceT = class {
  constructor(frameId = BigInt("0"), width = 0, height = 0, originX = 0, originY = 0, extentWidth = 0, extentHeight = 0) {
    this.frameId = frameId;
    this.width = width;
    this.height = height;
    this.originX = originX;
    this.originY = originY;
    this.extentWidth = extentWidth;
    this.extentHeight = extentHeight;
  }
  pack(builder) {
    return ImageSpace.createImageSpace(builder, this.frameId, this.width, this.height, this.originX, this.originY, this.extentWidth, this.extentHeight);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/bounding-box.js
var BoundingBox = class _BoundingBox {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsBoundingBox(bb, obj) {
    return (obj || new _BoundingBox()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsBoundingBox(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _BoundingBox()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  x() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  y() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  width() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  height() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  space(obj) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? (obj || new ImageSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  units() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : CoordinateUnits.Pixels;
  }
  static startBoundingBox(builder) {
    builder.startObject(6);
  }
  static addX(builder, x) {
    builder.addFieldFloat32(0, x, 0);
  }
  static addY(builder, y) {
    builder.addFieldFloat32(1, y, 0);
  }
  static addWidth(builder, width) {
    builder.addFieldFloat32(2, width, 0);
  }
  static addHeight(builder, height) {
    builder.addFieldFloat32(3, height, 0);
  }
  static addSpace(builder, spaceOffset) {
    builder.addFieldOffset(4, spaceOffset, 0);
  }
  static addUnits(builder, units) {
    builder.addFieldInt8(5, units, CoordinateUnits.Pixels);
  }
  static endBoundingBox(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new BoundingBoxT(this.x(), this.y(), this.width(), this.height(), this.space() !== null ? this.space().unpack() : null, this.units());
  }
  unpackTo(_o) {
    _o.x = this.x();
    _o.y = this.y();
    _o.width = this.width();
    _o.height = this.height();
    _o.space = this.space() !== null ? this.space().unpack() : null;
    _o.units = this.units();
  }
};
var BoundingBoxT = class {
  constructor(x = 0, y = 0, width = 0, height = 0, space = null, units = CoordinateUnits.Pixels) {
    this.x = x;
    this.y = y;
    this.width = width;
    this.height = height;
    this.space = space;
    this.units = units;
  }
  pack(builder) {
    const space = this.space !== null ? this.space.pack(builder) : 0;
    BoundingBox.startBoundingBox(builder);
    BoundingBox.addX(builder, this.x);
    BoundingBox.addY(builder, this.y);
    BoundingBox.addWidth(builder, this.width);
    BoundingBox.addHeight(builder, this.height);
    BoundingBox.addSpace(builder, space);
    BoundingBox.addUnits(builder, this.units);
    return BoundingBox.endBoundingBox(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-detection.js
var BoxDetection = class _BoxDetection {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsBoxDetection(bb, obj) {
    return (obj || new _BoxDetection()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsBoxDetection(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _BoxDetection()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  box(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new BoundingBox()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  confidence() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  classId() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : null;
  }
  text(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startBoxDetection(builder) {
    builder.startObject(5);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addBox(builder, boxOffset) {
    builder.addFieldOffset(1, boxOffset, 0);
  }
  static addConfidence(builder, confidence) {
    builder.addFieldFloat32(2, confidence, 0);
  }
  static addClassId(builder, classId) {
    builder.addFieldInt32(3, classId, null);
  }
  static addText(builder, textOffset) {
    builder.addFieldOffset(4, textOffset, 0);
  }
  static endBoxDetection(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new BoxDetectionT(this.object() !== null ? this.object().unpack() : null, this.box() !== null ? this.box().unpack() : null, this.confidence(), this.classId(), this.text());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.box = this.box() !== null ? this.box().unpack() : null;
    _o.confidence = this.confidence();
    _o.classId = this.classId();
    _o.text = this.text();
  }
};
var BoxDetectionT = class {
  constructor(object = null, box = null, confidence = 0, classId = null, text3 = null) {
    this.object = object;
    this.box = box;
    this.confidence = confidence;
    this.classId = classId;
    this.text = text3;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const box = this.box !== null ? this.box.pack(builder) : 0;
    const text3 = this.text !== null ? builder.createString(this.text) : 0;
    BoxDetection.startBoxDetection(builder);
    BoxDetection.addObject(builder, object);
    BoxDetection.addBox(builder, box);
    BoxDetection.addConfidence(builder, this.confidence);
    if (this.classId !== null)
      BoxDetection.addClassId(builder, this.classId);
    BoxDetection.addText(builder, text3);
    return BoxDetection.endBoxDetection(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-detections.js
var BoxDetections = class _BoxDetections {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsBoxDetections(bb, obj) {
    return (obj || new _BoxDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsBoxDetections(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _BoxDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("BDET");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  detections(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new BoxDetection()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  detectionsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startBoxDetections(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addDetections(builder, detectionsOffset) {
    builder.addFieldOffset(3, detectionsOffset, 0);
  }
  static createDetectionsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startDetectionsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endBoxDetections(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishBoxDetectionsBuffer(builder, offset) {
    builder.finish(offset, "BDET");
  }
  static finishSizePrefixedBoxDetectionsBuffer(builder, offset) {
    builder.finish(offset, "BDET", true);
  }
  unpack() {
    return new BoxDetectionsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.detections.bind(this), this.detectionsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.detections = this.bb.createObjList(this.detections.bind(this), this.detectionsLength());
  }
};
var BoxDetectionsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, detections = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.detections = detections;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const detections = BoxDetections.createDetectionsVector(builder, builder.createObjectOffsetList(this.detections));
    BoxDetections.startBoxDetections(builder);
    BoxDetections.addSchemaMajor(builder, this.schemaMajor);
    BoxDetections.addSchemaMinor(builder, this.schemaMinor);
    BoxDetections.addLayer(builder, layer2);
    BoxDetections.addDetections(builder, detections);
    return BoxDetections.endBoxDetections(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-box.js
var PromptBox = class _PromptBox {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPromptBox(bb, obj) {
    return (obj || new _PromptBox()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPromptBox(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PromptBox()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  left() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  top() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  right() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  bottom() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  static startPromptBox(builder) {
    builder.startObject(4);
  }
  static addLeft(builder, left) {
    builder.addFieldFloat64(0, left, 0);
  }
  static addTop(builder, top) {
    builder.addFieldFloat64(1, top, 0);
  }
  static addRight(builder, right) {
    builder.addFieldFloat64(2, right, 0);
  }
  static addBottom(builder, bottom) {
    builder.addFieldFloat64(3, bottom, 0);
  }
  static endPromptBox(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createPromptBox(builder, left, top, right, bottom) {
    _PromptBox.startPromptBox(builder);
    _PromptBox.addLeft(builder, left);
    _PromptBox.addTop(builder, top);
    _PromptBox.addRight(builder, right);
    _PromptBox.addBottom(builder, bottom);
    return _PromptBox.endPromptBox(builder);
  }
  unpack() {
    return new PromptBoxT(this.left(), this.top(), this.right(), this.bottom());
  }
  unpackTo(_o) {
    _o.left = this.left();
    _o.top = this.top();
    _o.right = this.right();
    _o.bottom = this.bottom();
  }
};
var PromptBoxT = class {
  constructor(left = 0, top = 0, right = 0, bottom = 0) {
    this.left = left;
    this.top = top;
    this.right = right;
    this.bottom = bottom;
  }
  pack(builder) {
    return PromptBox.createPromptBox(builder, this.left, this.top, this.right, this.bottom);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-prompt-payload.js
var BoxPromptPayload = class _BoxPromptPayload {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsBoxPromptPayload(bb, obj) {
    return (obj || new _BoxPromptPayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsBoxPromptPayload(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _BoxPromptPayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  box(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new PromptBox()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startBoxPromptPayload(builder) {
    builder.startObject(1);
  }
  static addBox(builder, boxOffset) {
    builder.addFieldOffset(0, boxOffset, 0);
  }
  static endBoxPromptPayload(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createBoxPromptPayload(builder, boxOffset) {
    _BoxPromptPayload.startBoxPromptPayload(builder);
    _BoxPromptPayload.addBox(builder, boxOffset);
    return _BoxPromptPayload.endBoxPromptPayload(builder);
  }
  unpack() {
    return new BoxPromptPayloadT(this.box() !== null ? this.box().unpack() : null);
  }
  unpackTo(_o) {
    _o.box = this.box() !== null ? this.box().unpack() : null;
  }
};
var BoxPromptPayloadT = class {
  constructor(box = null) {
    this.box = box;
  }
  pack(builder) {
    const box = this.box !== null ? this.box.pack(builder) : 0;
    return BoxPromptPayload.createBoxPromptPayload(builder, box);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/request-application.js
var RequestApplication;
(function(RequestApplication2) {
  RequestApplication2[RequestApplication2["UntilReplaced"] = 0] = "UntilReplaced";
})(RequestApplication || (RequestApplication = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/request-destination.js
var RequestDestination = class _RequestDestination {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsRequestDestination(bb, obj) {
    return (obj || new _RequestDestination()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsRequestDestination(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _RequestDestination()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  inferenceInstance(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  sourceName(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startRequestDestination(builder) {
    builder.startObject(2);
  }
  static addInferenceInstance(builder, inferenceInstanceOffset) {
    builder.addFieldOffset(0, inferenceInstanceOffset, 0);
  }
  static addSourceName(builder, sourceNameOffset) {
    builder.addFieldOffset(1, sourceNameOffset, 0);
  }
  static endRequestDestination(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createRequestDestination(builder, inferenceInstanceOffset, sourceNameOffset) {
    _RequestDestination.startRequestDestination(builder);
    _RequestDestination.addInferenceInstance(builder, inferenceInstanceOffset);
    _RequestDestination.addSourceName(builder, sourceNameOffset);
    return _RequestDestination.endRequestDestination(builder);
  }
  unpack() {
    return new RequestDestinationT(this.inferenceInstance(), this.sourceName());
  }
  unpackTo(_o) {
    _o.inferenceInstance = this.inferenceInstance();
    _o.sourceName = this.sourceName();
  }
};
var RequestDestinationT = class {
  constructor(inferenceInstance = null, sourceName = null) {
    this.inferenceInstance = inferenceInstance;
    this.sourceName = sourceName;
  }
  pack(builder) {
    const inferenceInstance = this.inferenceInstance !== null ? builder.createString(this.inferenceInstance) : 0;
    const sourceName = this.sourceName !== null ? builder.createString(this.sourceName) : 0;
    return RequestDestination.createRequestDestination(builder, inferenceInstance, sourceName);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/request-envelope.js
var RequestEnvelope = class _RequestEnvelope {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsRequestEnvelope(bb, obj) {
    return (obj || new _RequestEnvelope()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsRequestEnvelope(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _RequestEnvelope()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  requestId() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  revision() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  destination(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new RequestDestination()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  application() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : RequestApplication.UntilReplaced;
  }
  static startRequestEnvelope(builder) {
    builder.startObject(4);
  }
  static addRequestId(builder, requestId) {
    builder.addFieldInt64(0, requestId, BigInt("0"));
  }
  static addRevision(builder, revision) {
    builder.addFieldInt64(1, revision, BigInt("0"));
  }
  static addDestination(builder, destinationOffset) {
    builder.addFieldOffset(2, destinationOffset, 0);
  }
  static addApplication(builder, application) {
    builder.addFieldInt8(3, application, RequestApplication.UntilReplaced);
  }
  static endRequestEnvelope(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new RequestEnvelopeT(this.requestId(), this.revision(), this.destination() !== null ? this.destination().unpack() : null, this.application());
  }
  unpackTo(_o) {
    _o.requestId = this.requestId();
    _o.revision = this.revision();
    _o.destination = this.destination() !== null ? this.destination().unpack() : null;
    _o.application = this.application();
  }
};
var RequestEnvelopeT = class {
  constructor(requestId = BigInt("0"), revision = BigInt("0"), destination = null, application = RequestApplication.UntilReplaced) {
    this.requestId = requestId;
    this.revision = revision;
    this.destination = destination;
    this.application = application;
  }
  pack(builder) {
    const destination = this.destination !== null ? this.destination.pack(builder) : 0;
    RequestEnvelope.startRequestEnvelope(builder);
    RequestEnvelope.addRequestId(builder, this.requestId);
    RequestEnvelope.addRevision(builder, this.revision);
    RequestEnvelope.addDestination(builder, destination);
    RequestEnvelope.addApplication(builder, this.application);
    return RequestEnvelope.endRequestEnvelope(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/box-prompt-inputs.js
var BoxPromptInputs = class _BoxPromptInputs {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsBoxPromptInputs(bb, obj) {
    return (obj || new _BoxPromptInputs()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsBoxPromptInputs(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _BoxPromptInputs()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("BPRM");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  request(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new RequestEnvelope()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  payload(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new BoxPromptPayload()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startBoxPromptInputs(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addRequest(builder, requestOffset) {
    builder.addFieldOffset(2, requestOffset, 0);
  }
  static addPayload(builder, payloadOffset) {
    builder.addFieldOffset(3, payloadOffset, 0);
  }
  static endBoxPromptInputs(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishBoxPromptInputsBuffer(builder, offset) {
    builder.finish(offset, "BPRM");
  }
  static finishSizePrefixedBoxPromptInputsBuffer(builder, offset) {
    builder.finish(offset, "BPRM", true);
  }
  unpack() {
    return new BoxPromptInputsT(this.schemaMajor(), this.schemaMinor(), this.request() !== null ? this.request().unpack() : null, this.payload() !== null ? this.payload().unpack() : null);
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.request = this.request() !== null ? this.request().unpack() : null;
    _o.payload = this.payload() !== null ? this.payload().unpack() : null;
  }
};
var BoxPromptInputsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, request3 = null, payload = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.request = request3;
    this.payload = payload;
  }
  pack(builder) {
    const request3 = this.request !== null ? this.request.pack(builder) : 0;
    const payload = this.payload !== null ? this.payload.pack(builder) : 0;
    BoxPromptInputs.startBoxPromptInputs(builder);
    BoxPromptInputs.addSchemaMajor(builder, this.schemaMajor);
    BoxPromptInputs.addSchemaMinor(builder, this.schemaMinor);
    BoxPromptInputs.addRequest(builder, request3);
    BoxPromptInputs.addPayload(builder, payload);
    return BoxPromptInputs.endBoxPromptInputs(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/camera-contact-result.js
var CameraContactResult = class _CameraContactResult {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsCameraContactResult(bb, obj) {
    return (obj || new _CameraContactResult()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsCameraContactResult(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _CameraContactResult()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  inContact() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : false;
  }
  confidence() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  modelClassIndex() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : null;
  }
  static startCameraContactResult(builder) {
    builder.startObject(3);
  }
  static addInContact(builder, inContact) {
    builder.addFieldInt8(0, +inContact, 0);
  }
  static addConfidence(builder, confidence) {
    builder.addFieldFloat32(1, confidence, null);
  }
  static addModelClassIndex(builder, modelClassIndex) {
    builder.addFieldInt32(2, modelClassIndex, null);
  }
  static endCameraContactResult(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createCameraContactResult(builder, inContact, confidence, modelClassIndex) {
    _CameraContactResult.startCameraContactResult(builder);
    _CameraContactResult.addInContact(builder, inContact);
    if (confidence !== null)
      _CameraContactResult.addConfidence(builder, confidence);
    if (modelClassIndex !== null)
      _CameraContactResult.addModelClassIndex(builder, modelClassIndex);
    return _CameraContactResult.endCameraContactResult(builder);
  }
  unpack() {
    return new CameraContactResultT(this.inContact(), this.confidence(), this.modelClassIndex());
  }
  unpackTo(_o) {
    _o.inContact = this.inContact();
    _o.confidence = this.confidence();
    _o.modelClassIndex = this.modelClassIndex();
  }
};
var CameraContactResultT = class {
  constructor(inContact = false, confidence = null, modelClassIndex = null) {
    this.inContact = inContact;
    this.confidence = confidence;
    this.modelClassIndex = modelClassIndex;
  }
  pack(builder) {
    return CameraContactResult.createCameraContactResult(builder, this.inContact, this.confidence, this.modelClassIndex);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/camera-contact.js
var CameraContact = class _CameraContact {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsCameraContact(bb, obj) {
    return (obj || new _CameraContact()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsCameraContact(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _CameraContact()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  result(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new CameraContactResult()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  subjectId() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  static startCameraContact(builder) {
    builder.startObject(3);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addResult(builder, resultOffset) {
    builder.addFieldOffset(1, resultOffset, 0);
  }
  static addSubjectId(builder, subjectId) {
    builder.addFieldInt64(2, subjectId, null);
  }
  static endCameraContact(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new CameraContactT(this.object() !== null ? this.object().unpack() : null, this.result() !== null ? this.result().unpack() : null, this.subjectId());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.result = this.result() !== null ? this.result().unpack() : null;
    _o.subjectId = this.subjectId();
  }
};
var CameraContactT = class {
  constructor(object = null, result = null, subjectId = null) {
    this.object = object;
    this.result = result;
    this.subjectId = subjectId;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const result = this.result !== null ? this.result.pack(builder) : 0;
    CameraContact.startCameraContact(builder);
    CameraContact.addObject(builder, object);
    CameraContact.addResult(builder, result);
    if (this.subjectId !== null)
      CameraContact.addSubjectId(builder, this.subjectId);
    return CameraContact.endCameraContact(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/camera-contacts.js
var CameraContacts = class _CameraContacts {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsCameraContacts(bb, obj) {
    return (obj || new _CameraContacts()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsCameraContacts(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _CameraContacts()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("CCON");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  contacts(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new CameraContact()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  contactsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startCameraContacts(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addContacts(builder, contactsOffset) {
    builder.addFieldOffset(3, contactsOffset, 0);
  }
  static createContactsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startContactsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endCameraContacts(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishCameraContactsBuffer(builder, offset) {
    builder.finish(offset, "CCON");
  }
  static finishSizePrefixedCameraContactsBuffer(builder, offset) {
    builder.finish(offset, "CCON", true);
  }
  unpack() {
    return new CameraContactsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.contacts.bind(this), this.contactsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.contacts = this.bb.createObjList(this.contacts.bind(this), this.contactsLength());
  }
};
var CameraContactsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, contacts = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.contacts = contacts;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const contacts = CameraContacts.createContactsVector(builder, builder.createObjectOffsetList(this.contacts));
    CameraContacts.startCameraContacts(builder);
    CameraContacts.addSchemaMajor(builder, this.schemaMajor);
    CameraContacts.addSchemaMinor(builder, this.schemaMinor);
    CameraContacts.addLayer(builder, layer2);
    CameraContacts.addContacts(builder, contacts);
    return CameraContacts.endCameraContacts(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification-candidate.js
var ClassificationCandidate = class _ClassificationCandidate {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsClassificationCandidate(bb, obj) {
    return (obj || new _ClassificationCandidate()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsClassificationCandidate(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ClassificationCandidate()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  confidence() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  classId() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : null;
  }
  text(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startClassificationCandidate(builder) {
    builder.startObject(3);
  }
  static addConfidence(builder, confidence) {
    builder.addFieldFloat32(0, confidence, null);
  }
  static addClassId(builder, classId) {
    builder.addFieldInt32(1, classId, null);
  }
  static addText(builder, textOffset) {
    builder.addFieldOffset(2, textOffset, 0);
  }
  static endClassificationCandidate(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createClassificationCandidate(builder, confidence, classId, textOffset) {
    _ClassificationCandidate.startClassificationCandidate(builder);
    if (confidence !== null)
      _ClassificationCandidate.addConfidence(builder, confidence);
    if (classId !== null)
      _ClassificationCandidate.addClassId(builder, classId);
    _ClassificationCandidate.addText(builder, textOffset);
    return _ClassificationCandidate.endClassificationCandidate(builder);
  }
  unpack() {
    return new ClassificationCandidateT(this.confidence(), this.classId(), this.text());
  }
  unpackTo(_o) {
    _o.confidence = this.confidence();
    _o.classId = this.classId();
    _o.text = this.text();
  }
};
var ClassificationCandidateT = class {
  constructor(confidence = null, classId = null, text3 = null) {
    this.confidence = confidence;
    this.classId = classId;
    this.text = text3;
  }
  pack(builder) {
    const text3 = this.text !== null ? builder.createString(this.text) : 0;
    return ClassificationCandidate.createClassificationCandidate(builder, this.confidence, this.classId, text3);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classification.js
var Classification = class _Classification {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsClassification(bb, obj) {
    return (obj || new _Classification()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsClassification(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _Classification()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  candidates(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new ClassificationCandidate()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  candidatesLength() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  labelSet(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  kind() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : ClassificationKind.Unspecified;
  }
  subjectId() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  observedImage(obj) {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? (obj || new ImageSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startClassification(builder) {
    builder.startObject(6);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addCandidates(builder, candidatesOffset) {
    builder.addFieldOffset(1, candidatesOffset, 0);
  }
  static createCandidatesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startCandidatesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addLabelSet(builder, labelSetOffset) {
    builder.addFieldOffset(2, labelSetOffset, 0);
  }
  static addKind(builder, kind) {
    builder.addFieldInt8(3, kind, ClassificationKind.Unspecified);
  }
  static addSubjectId(builder, subjectId) {
    builder.addFieldInt64(4, subjectId, null);
  }
  static addObservedImage(builder, observedImageOffset) {
    builder.addFieldOffset(5, observedImageOffset, 0);
  }
  static endClassification(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createClassification(builder, objectOffset, candidatesOffset, labelSetOffset, kind, subjectId, observedImageOffset = 0) {
    _Classification.startClassification(builder);
    _Classification.addObject(builder, objectOffset);
    _Classification.addCandidates(builder, candidatesOffset);
    _Classification.addLabelSet(builder, labelSetOffset);
    _Classification.addKind(builder, kind);
    if (subjectId !== null)
      _Classification.addSubjectId(builder, subjectId);
    _Classification.addObservedImage(builder, observedImageOffset);
    return _Classification.endClassification(builder);
  }
  unpack() {
    return new ClassificationT(this.object() !== null ? this.object().unpack() : null, this.bb.createObjList(this.candidates.bind(this), this.candidatesLength()), this.labelSet(), this.kind(), this.subjectId(), this.observedImage() !== null ? this.observedImage().unpack() : null);
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.candidates = this.bb.createObjList(this.candidates.bind(this), this.candidatesLength());
    _o.labelSet = this.labelSet();
    _o.kind = this.kind();
    _o.subjectId = this.subjectId();
    _o.observedImage = this.observedImage() !== null ? this.observedImage().unpack() : null;
  }
};
var ClassificationT = class {
  constructor(object = null, candidates = [], labelSet = null, kind = ClassificationKind.Unspecified, subjectId = null, observedImage = null) {
    this.object = object;
    this.candidates = candidates;
    this.labelSet = labelSet;
    this.kind = kind;
    this.subjectId = subjectId;
    this.observedImage = observedImage;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const candidates = Classification.createCandidatesVector(builder, builder.createObjectOffsetList(this.candidates));
    const labelSet = this.labelSet !== null ? builder.createString(this.labelSet) : 0;
    const observedImage = this.observedImage != null ? this.observedImage.pack(builder) : 0;
    Classification.startClassification(builder);
    Classification.addObject(builder, object);
    Classification.addCandidates(builder, candidates);
    Classification.addLabelSet(builder, labelSet);
    Classification.addKind(builder, this.kind);
    if (this.subjectId !== null)
      Classification.addSubjectId(builder, this.subjectId);
    Classification.addObservedImage(builder, observedImage);
    return Classification.endClassification(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/classifications.js
var Classifications = class _Classifications {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsClassifications(bb, obj) {
    return (obj || new _Classifications()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsClassifications(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _Classifications()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("CLSF");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  classifications(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new Classification()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  classificationsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startClassifications(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addClassifications(builder, classificationsOffset) {
    builder.addFieldOffset(3, classificationsOffset, 0);
  }
  static createClassificationsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startClassificationsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endClassifications(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishClassificationsBuffer(builder, offset) {
    builder.finish(offset, "CLSF");
  }
  static finishSizePrefixedClassificationsBuffer(builder, offset) {
    builder.finish(offset, "CLSF", true);
  }
  unpack() {
    return new ClassificationsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.classifications.bind(this), this.classificationsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.classifications = this.bb.createObjList(this.classifications.bind(this), this.classificationsLength());
  }
};
var ClassificationsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, classifications = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.classifications = classifications;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const classifications = Classifications.createClassificationsVector(builder, builder.createObjectOffsetList(this.classifications));
    Classifications.startClassifications(builder);
    Classifications.addSchemaMajor(builder, this.schemaMajor);
    Classifications.addSchemaMinor(builder, this.schemaMinor);
    Classifications.addLayer(builder, layer2);
    Classifications.addClassifications(builder, classifications);
    return Classifications.endClassifications(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/filtered-detections.js
var FilteredDetections = class _FilteredDetections {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsFilteredDetections(bb, obj) {
    return (obj || new _FilteredDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsFilteredDetections(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _FilteredDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("FDET");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sourceProducer(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  sourcePayloadType(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  filteredObjectIds(index) {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb.__vector(this.bb_pos + offset) + index * 8) : BigInt(0);
  }
  filteredObjectIdsLength() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  policyRevision() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  static startFilteredDetections(builder) {
    builder.startObject(7);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addSourceProducer(builder, sourceProducerOffset) {
    builder.addFieldOffset(3, sourceProducerOffset, 0);
  }
  static addSourcePayloadType(builder, sourcePayloadTypeOffset) {
    builder.addFieldOffset(4, sourcePayloadTypeOffset, 0);
  }
  static addFilteredObjectIds(builder, filteredObjectIdsOffset) {
    builder.addFieldOffset(5, filteredObjectIdsOffset, 0);
  }
  static createFilteredObjectIdsVector(builder, data) {
    builder.startVector(8, data.length, 8);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addInt64(data[i]);
    }
    return builder.endVector();
  }
  static startFilteredObjectIdsVector(builder, numElems) {
    builder.startVector(8, numElems, 8);
  }
  static addPolicyRevision(builder, policyRevision) {
    builder.addFieldInt64(6, policyRevision, BigInt("0"));
  }
  static endFilteredDetections(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishFilteredDetectionsBuffer(builder, offset) {
    builder.finish(offset, "FDET");
  }
  static finishSizePrefixedFilteredDetectionsBuffer(builder, offset) {
    builder.finish(offset, "FDET", true);
  }
  unpack() {
    return new FilteredDetectionsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.sourceProducer(), this.sourcePayloadType(), this.bb.createScalarList(this.filteredObjectIds.bind(this), this.filteredObjectIdsLength()), this.policyRevision());
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.sourceProducer = this.sourceProducer();
    _o.sourcePayloadType = this.sourcePayloadType();
    _o.filteredObjectIds = this.bb.createScalarList(this.filteredObjectIds.bind(this), this.filteredObjectIdsLength());
    _o.policyRevision = this.policyRevision();
  }
};
var FilteredDetectionsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, sourceProducer = null, sourcePayloadType = null, filteredObjectIds = [], policyRevision = BigInt("0")) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.sourceProducer = sourceProducer;
    this.sourcePayloadType = sourcePayloadType;
    this.filteredObjectIds = filteredObjectIds;
    this.policyRevision = policyRevision;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const sourceProducer = this.sourceProducer !== null ? builder.createString(this.sourceProducer) : 0;
    const sourcePayloadType = this.sourcePayloadType !== null ? builder.createString(this.sourcePayloadType) : 0;
    const filteredObjectIds = FilteredDetections.createFilteredObjectIdsVector(builder, this.filteredObjectIds);
    FilteredDetections.startFilteredDetections(builder);
    FilteredDetections.addSchemaMajor(builder, this.schemaMajor);
    FilteredDetections.addSchemaMinor(builder, this.schemaMinor);
    FilteredDetections.addLayer(builder, layer2);
    FilteredDetections.addSourceProducer(builder, sourceProducer);
    FilteredDetections.addSourcePayloadType(builder, sourcePayloadType);
    FilteredDetections.addFilteredObjectIds(builder, filteredObjectIds);
    FilteredDetections.addPolicyRevision(builder, this.policyRevision);
    return FilteredDetections.endFilteredDetections(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/audio-frame-context.js
var AudioFrameContext = class _AudioFrameContext {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsAudioFrameContext(bb, obj) {
    return (obj || new _AudioFrameContext()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsAudioFrameContext(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _AudioFrameContext()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  originalChannels() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  originalFrequency() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  originalSampleCount() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  cutLeftSampleCount() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  cutRightSampleCount() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  presentationTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  static startAudioFrameContext(builder) {
    builder.startObject(7);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addOriginalChannels(builder, originalChannels) {
    builder.addFieldInt64(1, originalChannels, BigInt("0"));
  }
  static addOriginalFrequency(builder, originalFrequency) {
    builder.addFieldInt64(2, originalFrequency, BigInt("0"));
  }
  static addOriginalSampleCount(builder, originalSampleCount) {
    builder.addFieldInt64(3, originalSampleCount, BigInt("0"));
  }
  static addCutLeftSampleCount(builder, cutLeftSampleCount) {
    builder.addFieldInt64(4, cutLeftSampleCount, BigInt("0"));
  }
  static addCutRightSampleCount(builder, cutRightSampleCount) {
    builder.addFieldInt64(5, cutRightSampleCount, BigInt("0"));
  }
  static addPresentationTsNs(builder, presentationTsNs) {
    builder.addFieldInt64(6, presentationTsNs, null);
  }
  static endAudioFrameContext(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createAudioFrameContext(builder, objectOffset, originalChannels, originalFrequency, originalSampleCount, cutLeftSampleCount, cutRightSampleCount, presentationTsNs) {
    _AudioFrameContext.startAudioFrameContext(builder);
    _AudioFrameContext.addObject(builder, objectOffset);
    _AudioFrameContext.addOriginalChannels(builder, originalChannels);
    _AudioFrameContext.addOriginalFrequency(builder, originalFrequency);
    _AudioFrameContext.addOriginalSampleCount(builder, originalSampleCount);
    _AudioFrameContext.addCutLeftSampleCount(builder, cutLeftSampleCount);
    _AudioFrameContext.addCutRightSampleCount(builder, cutRightSampleCount);
    if (presentationTsNs !== null)
      _AudioFrameContext.addPresentationTsNs(builder, presentationTsNs);
    return _AudioFrameContext.endAudioFrameContext(builder);
  }
  unpack() {
    return new AudioFrameContextT(this.object() !== null ? this.object().unpack() : null, this.originalChannels(), this.originalFrequency(), this.originalSampleCount(), this.cutLeftSampleCount(), this.cutRightSampleCount(), this.presentationTsNs());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.originalChannels = this.originalChannels();
    _o.originalFrequency = this.originalFrequency();
    _o.originalSampleCount = this.originalSampleCount();
    _o.cutLeftSampleCount = this.cutLeftSampleCount();
    _o.cutRightSampleCount = this.cutRightSampleCount();
    _o.presentationTsNs = this.presentationTsNs();
  }
};
var AudioFrameContextT = class {
  constructor(object = null, originalChannels = BigInt("0"), originalFrequency = BigInt("0"), originalSampleCount = BigInt("0"), cutLeftSampleCount = BigInt("0"), cutRightSampleCount = BigInt("0"), presentationTsNs = null) {
    this.object = object;
    this.originalChannels = originalChannels;
    this.originalFrequency = originalFrequency;
    this.originalSampleCount = originalSampleCount;
    this.cutLeftSampleCount = cutLeftSampleCount;
    this.cutRightSampleCount = cutRightSampleCount;
    this.presentationTsNs = presentationTsNs;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    return AudioFrameContext.createAudioFrameContext(builder, object, this.originalChannels, this.originalFrequency, this.originalSampleCount, this.cutLeftSampleCount, this.cutRightSampleCount, this.presentationTsNs);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/video-frame-context.js
var VideoFrameContext = class _VideoFrameContext {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVideoFrameContext(bb, obj) {
    return (obj || new _VideoFrameContext()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVideoFrameContext(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VideoFrameContext()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  originalWidth() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  originalHeight() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  presentationTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  static startVideoFrameContext(builder) {
    builder.startObject(4);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addOriginalWidth(builder, originalWidth) {
    builder.addFieldInt64(1, originalWidth, BigInt("0"));
  }
  static addOriginalHeight(builder, originalHeight) {
    builder.addFieldInt64(2, originalHeight, BigInt("0"));
  }
  static addPresentationTsNs(builder, presentationTsNs) {
    builder.addFieldInt64(3, presentationTsNs, null);
  }
  static endVideoFrameContext(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createVideoFrameContext(builder, objectOffset, originalWidth, originalHeight, presentationTsNs) {
    _VideoFrameContext.startVideoFrameContext(builder);
    _VideoFrameContext.addObject(builder, objectOffset);
    _VideoFrameContext.addOriginalWidth(builder, originalWidth);
    _VideoFrameContext.addOriginalHeight(builder, originalHeight);
    if (presentationTsNs !== null)
      _VideoFrameContext.addPresentationTsNs(builder, presentationTsNs);
    return _VideoFrameContext.endVideoFrameContext(builder);
  }
  unpack() {
    return new VideoFrameContextT(this.object() !== null ? this.object().unpack() : null, this.originalWidth(), this.originalHeight(), this.presentationTsNs());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.originalWidth = this.originalWidth();
    _o.originalHeight = this.originalHeight();
    _o.presentationTsNs = this.presentationTsNs();
  }
};
var VideoFrameContextT = class {
  constructor(object = null, originalWidth = BigInt("0"), originalHeight = BigInt("0"), presentationTsNs = null) {
    this.object = object;
    this.originalWidth = originalWidth;
    this.originalHeight = originalHeight;
    this.presentationTsNs = presentationTsNs;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    return VideoFrameContext.createVideoFrameContext(builder, object, this.originalWidth, this.originalHeight, this.presentationTsNs);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-context.js
var FrameContext = class _FrameContext {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsFrameContext(bb, obj) {
    return (obj || new _FrameContext()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsFrameContext(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _FrameContext()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("FCTX");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  video(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new VideoFrameContext()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  audio(obj) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? (obj || new AudioFrameContext()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startFrameContext(builder) {
    builder.startObject(5);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addVideo(builder, videoOffset) {
    builder.addFieldOffset(3, videoOffset, 0);
  }
  static addAudio(builder, audioOffset) {
    builder.addFieldOffset(4, audioOffset, 0);
  }
  static endFrameContext(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishFrameContextBuffer(builder, offset) {
    builder.finish(offset, "FCTX");
  }
  static finishSizePrefixedFrameContextBuffer(builder, offset) {
    builder.finish(offset, "FCTX", true);
  }
  unpack() {
    return new FrameContextT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.video() !== null ? this.video().unpack() : null, this.audio() !== null ? this.audio().unpack() : null);
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.video = this.video() !== null ? this.video().unpack() : null;
    _o.audio = this.audio() !== null ? this.audio().unpack() : null;
  }
};
var FrameContextT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, video6 = null, audio = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.video = video6;
    this.audio = audio;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const video6 = this.video !== null ? this.video.pack(builder) : 0;
    const audio = this.audio !== null ? this.audio.pack(builder) : 0;
    FrameContext.startFrameContext(builder);
    FrameContext.addSchemaMajor(builder, this.schemaMajor);
    FrameContext.addSchemaMinor(builder, this.schemaMinor);
    FrameContext.addLayer(builder, layer2);
    FrameContext.addVideo(builder, video6);
    FrameContext.addAudio(builder, audio);
    return FrameContext.endFrameContext(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-identity.js
var FrameIdentity = class _FrameIdentity {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsFrameIdentity(bb, obj) {
    return (obj || new _FrameIdentity()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsFrameIdentity(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _FrameIdentity()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("FRID");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  frameId() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  static startFrameIdentity(builder) {
    builder.startObject(3);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addFrameId(builder, frameId) {
    builder.addFieldInt64(2, frameId, null);
  }
  static endFrameIdentity(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishFrameIdentityBuffer(builder, offset) {
    builder.finish(offset, "FRID");
  }
  static finishSizePrefixedFrameIdentityBuffer(builder, offset) {
    builder.finish(offset, "FRID", true);
  }
  static createFrameIdentity(builder, schemaMajor, schemaMinor, frameId) {
    _FrameIdentity.startFrameIdentity(builder);
    _FrameIdentity.addSchemaMajor(builder, schemaMajor);
    _FrameIdentity.addSchemaMinor(builder, schemaMinor);
    if (frameId !== null)
      _FrameIdentity.addFrameId(builder, frameId);
    return _FrameIdentity.endFrameIdentity(builder);
  }
  unpack() {
    return new FrameIdentityT(this.schemaMajor(), this.schemaMinor(), this.frameId());
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.frameId = this.frameId();
  }
};
var FrameIdentityT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, frameId = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.frameId = frameId;
  }
  pack(builder) {
    return FrameIdentity.createFrameIdentity(builder, this.schemaMajor, this.schemaMinor, this.frameId);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-angles.js
var GazeAngles = class _GazeAngles {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsGazeAngles(bb, obj) {
    return (obj || new _GazeAngles()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsGazeAngles(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _GazeAngles()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  yawDegrees() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  pitchDegrees() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  static startGazeAngles(builder) {
    builder.startObject(2);
  }
  static addYawDegrees(builder, yawDegrees) {
    builder.addFieldFloat32(0, yawDegrees, 0);
  }
  static addPitchDegrees(builder, pitchDegrees) {
    builder.addFieldFloat32(1, pitchDegrees, 0);
  }
  static endGazeAngles(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createGazeAngles(builder, yawDegrees, pitchDegrees) {
    _GazeAngles.startGazeAngles(builder);
    _GazeAngles.addYawDegrees(builder, yawDegrees);
    _GazeAngles.addPitchDegrees(builder, pitchDegrees);
    return _GazeAngles.endGazeAngles(builder);
  }
  unpack() {
    return new GazeAnglesT(this.yawDegrees(), this.pitchDegrees());
  }
  unpackTo(_o) {
    _o.yawDegrees = this.yawDegrees();
    _o.pitchDegrees = this.pitchDegrees();
  }
};
var GazeAnglesT = class {
  constructor(yawDegrees = 0, pitchDegrees = 0) {
    this.yawDegrees = yawDegrees;
    this.pitchDegrees = pitchDegrees;
  }
  pack(builder) {
    return GazeAngles.createGazeAngles(builder, this.yawDegrees, this.pitchDegrees);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-measurement.js
var GazeMeasurement = class _GazeMeasurement {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsGazeMeasurement(bb, obj) {
    return (obj || new _GazeMeasurement()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsGazeMeasurement(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _GazeMeasurement()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  subjectId() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  angles(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new GazeAngles()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  confidence() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  static startGazeMeasurement(builder) {
    builder.startObject(4);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addSubjectId(builder, subjectId) {
    builder.addFieldInt64(1, subjectId, null);
  }
  static addAngles(builder, anglesOffset) {
    builder.addFieldOffset(2, anglesOffset, 0);
  }
  static addConfidence(builder, confidence) {
    builder.addFieldFloat32(3, confidence, null);
  }
  static endGazeMeasurement(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new GazeMeasurementT(this.object() !== null ? this.object().unpack() : null, this.subjectId(), this.angles() !== null ? this.angles().unpack() : null, this.confidence());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.subjectId = this.subjectId();
    _o.angles = this.angles() !== null ? this.angles().unpack() : null;
    _o.confidence = this.confidence();
  }
};
var GazeMeasurementT = class {
  constructor(object = null, subjectId = null, angles = null, confidence = null) {
    this.object = object;
    this.subjectId = subjectId;
    this.angles = angles;
    this.confidence = confidence;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const angles = this.angles !== null ? this.angles.pack(builder) : 0;
    GazeMeasurement.startGazeMeasurement(builder);
    GazeMeasurement.addObject(builder, object);
    if (this.subjectId !== null)
      GazeMeasurement.addSubjectId(builder, this.subjectId);
    GazeMeasurement.addAngles(builder, angles);
    if (this.confidence !== null)
      GazeMeasurement.addConfidence(builder, this.confidence);
    return GazeMeasurement.endGazeMeasurement(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/gaze-measurements.js
var GazeMeasurements = class _GazeMeasurements {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsGazeMeasurements(bb, obj) {
    return (obj || new _GazeMeasurements()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsGazeMeasurements(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _GazeMeasurements()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("GZMS");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  measurements(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new GazeMeasurement()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  measurementsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startGazeMeasurements(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addMeasurements(builder, measurementsOffset) {
    builder.addFieldOffset(3, measurementsOffset, 0);
  }
  static createMeasurementsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startMeasurementsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endGazeMeasurements(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishGazeMeasurementsBuffer(builder, offset) {
    builder.finish(offset, "GZMS");
  }
  static finishSizePrefixedGazeMeasurementsBuffer(builder, offset) {
    builder.finish(offset, "GZMS", true);
  }
  unpack() {
    return new GazeMeasurementsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.measurements.bind(this), this.measurementsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.measurements = this.bb.createObjList(this.measurements.bind(this), this.measurementsLength());
  }
};
var GazeMeasurementsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, measurements = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.measurements = measurements;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const measurements = GazeMeasurements.createMeasurementsVector(builder, builder.createObjectOffsetList(this.measurements));
    GazeMeasurements.startGazeMeasurements(builder);
    GazeMeasurements.addSchemaMajor(builder, this.schemaMajor);
    GazeMeasurements.addSchemaMinor(builder, this.schemaMinor);
    GazeMeasurements.addLayer(builder, layer2);
    GazeMeasurements.addMeasurements(builder, measurements);
    return GazeMeasurements.endGazeMeasurements(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/inference-region.js
var InferenceRegion = class _InferenceRegion {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsInferenceRegion(bb, obj) {
    return (obj || new _InferenceRegion()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsInferenceRegion(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _InferenceRegion()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("IREG");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  space(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new ImageSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  explicitlyConfigured() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : null;
  }
  static startInferenceRegion(builder) {
    builder.startObject(5);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addSpace(builder, spaceOffset) {
    builder.addFieldOffset(3, spaceOffset, 0);
  }
  static addExplicitlyConfigured(builder, explicitlyConfigured) {
    builder.addFieldInt8(4, +explicitlyConfigured, null);
  }
  static endInferenceRegion(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishInferenceRegionBuffer(builder, offset) {
    builder.finish(offset, "IREG");
  }
  static finishSizePrefixedInferenceRegionBuffer(builder, offset) {
    builder.finish(offset, "IREG", true);
  }
  unpack() {
    return new InferenceRegionT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.space() !== null ? this.space().unpack() : null, this.explicitlyConfigured());
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.space = this.space() !== null ? this.space().unpack() : null;
    _o.explicitlyConfigured = this.explicitlyConfigured();
  }
};
var InferenceRegionT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, space = null, explicitlyConfigured = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.space = space;
    this.explicitlyConfigured = explicitlyConfigured;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const space = this.space !== null ? this.space.pack(builder) : 0;
    InferenceRegion.startInferenceRegion(builder);
    InferenceRegion.addSchemaMajor(builder, this.schemaMajor);
    InferenceRegion.addSchemaMinor(builder, this.schemaMinor);
    InferenceRegion.addLayer(builder, layer2);
    InferenceRegion.addSpace(builder, space);
    if (this.explicitlyConfigured !== null)
      InferenceRegion.addExplicitlyConfigured(builder, this.explicitlyConfigured);
    return InferenceRegion.endInferenceRegion(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/bitmap-encoding.js
var BitmapEncoding;
(function(BitmapEncoding2) {
  BitmapEncoding2[BitmapEncoding2["Unspecified"] = 0] = "Unspecified";
  BitmapEncoding2[BitmapEncoding2["Uint8"] = 1] = "Uint8";
  BitmapEncoding2[BitmapEncoding2["Uint32LE"] = 2] = "Uint32LE";
})(BitmapEncoding || (BitmapEncoding = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/bitmap-data.js
var BitmapData = class _BitmapData {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsBitmapData(bb, obj) {
    return (obj || new _BitmapData()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsBitmapData(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _BitmapData()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  width() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  height() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  encoding() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : BitmapEncoding.Unspecified;
  }
  pixels(index) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint8(this.bb.__vector(this.bb_pos + offset) + index) : 0;
  }
  pixelsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  pixelsArray() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? new Uint8Array(this.bb.bytes().buffer, this.bb.bytes().byteOffset + this.bb.__vector(this.bb_pos + offset), this.bb.__vector_len(this.bb_pos + offset)) : null;
  }
  space(obj) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? (obj || new ImageSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startBitmapData(builder) {
    builder.startObject(5);
  }
  static addWidth(builder, width) {
    builder.addFieldInt32(0, width, 0);
  }
  static addHeight(builder, height) {
    builder.addFieldInt32(1, height, 0);
  }
  static addEncoding(builder, encoding) {
    builder.addFieldInt8(2, encoding, BitmapEncoding.Unspecified);
  }
  static addPixels(builder, pixelsOffset) {
    builder.addFieldOffset(3, pixelsOffset, 0);
  }
  static createPixelsVector(builder, data) {
    builder.startVector(1, data.length, 1);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addInt8(data[i]);
    }
    return builder.endVector();
  }
  static startPixelsVector(builder, numElems) {
    builder.startVector(1, numElems, 1);
  }
  static addSpace(builder, spaceOffset) {
    builder.addFieldOffset(4, spaceOffset, 0);
  }
  static endBitmapData(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new BitmapDataT(this.width(), this.height(), this.encoding(), this.bb.createScalarList(this.pixels.bind(this), this.pixelsLength()), this.space() !== null ? this.space().unpack() : null);
  }
  unpackTo(_o) {
    _o.width = this.width();
    _o.height = this.height();
    _o.encoding = this.encoding();
    _o.pixels = this.bb.createScalarList(this.pixels.bind(this), this.pixelsLength());
    _o.space = this.space() !== null ? this.space().unpack() : null;
  }
};
var BitmapDataT = class {
  constructor(width = 0, height = 0, encoding = BitmapEncoding.Unspecified, pixels = [], space = null) {
    this.width = width;
    this.height = height;
    this.encoding = encoding;
    this.pixels = pixels;
    this.space = space;
  }
  pack(builder) {
    const pixels = BitmapData.createPixelsVector(builder, this.pixels);
    const space = this.space !== null ? this.space.pack(builder) : 0;
    BitmapData.startBitmapData(builder);
    BitmapData.addWidth(builder, this.width);
    BitmapData.addHeight(builder, this.height);
    BitmapData.addEncoding(builder, this.encoding);
    BitmapData.addPixels(builder, pixels);
    BitmapData.addSpace(builder, space);
    return BitmapData.endBitmapData(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/instance-segmentation-mask.js
var InstanceSegmentationMask = class _InstanceSegmentationMask {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsInstanceSegmentationMask(bb, obj) {
    return (obj || new _InstanceSegmentationMask()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsInstanceSegmentationMask(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _InstanceSegmentationMask()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  bitmap(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new BitmapData()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  classId() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : null;
  }
  confidence() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  box(obj) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? (obj || new BoundingBox()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  labelSet(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startInstanceSegmentationMask(builder) {
    builder.startObject(6);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addBitmap(builder, bitmapOffset) {
    builder.addFieldOffset(1, bitmapOffset, 0);
  }
  static addClassId(builder, classId) {
    builder.addFieldInt32(2, classId, null);
  }
  static addConfidence(builder, confidence) {
    builder.addFieldFloat32(3, confidence, null);
  }
  static addBox(builder, boxOffset) {
    builder.addFieldOffset(4, boxOffset, 0);
  }
  static addLabelSet(builder, labelSetOffset) {
    builder.addFieldOffset(5, labelSetOffset, 0);
  }
  static endInstanceSegmentationMask(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new InstanceSegmentationMaskT(this.object() !== null ? this.object().unpack() : null, this.bitmap() !== null ? this.bitmap().unpack() : null, this.classId(), this.confidence(), this.box() !== null ? this.box().unpack() : null, this.labelSet());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.bitmap = this.bitmap() !== null ? this.bitmap().unpack() : null;
    _o.classId = this.classId();
    _o.confidence = this.confidence();
    _o.box = this.box() !== null ? this.box().unpack() : null;
    _o.labelSet = this.labelSet();
  }
};
var InstanceSegmentationMaskT = class {
  constructor(object = null, bitmap = null, classId = null, confidence = null, box = null, labelSet = null) {
    this.object = object;
    this.bitmap = bitmap;
    this.classId = classId;
    this.confidence = confidence;
    this.box = box;
    this.labelSet = labelSet;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const bitmap = this.bitmap !== null ? this.bitmap.pack(builder) : 0;
    const box = this.box !== null ? this.box.pack(builder) : 0;
    const labelSet = this.labelSet !== null ? builder.createString(this.labelSet) : 0;
    InstanceSegmentationMask.startInstanceSegmentationMask(builder);
    InstanceSegmentationMask.addObject(builder, object);
    InstanceSegmentationMask.addBitmap(builder, bitmap);
    if (this.classId !== null)
      InstanceSegmentationMask.addClassId(builder, this.classId);
    if (this.confidence !== null)
      InstanceSegmentationMask.addConfidence(builder, this.confidence);
    InstanceSegmentationMask.addBox(builder, box);
    InstanceSegmentationMask.addLabelSet(builder, labelSet);
    return InstanceSegmentationMask.endInstanceSegmentationMask(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/instance-segmentation-masks.js
var InstanceSegmentationMasks = class _InstanceSegmentationMasks {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsInstanceSegmentationMasks(bb, obj) {
    return (obj || new _InstanceSegmentationMasks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsInstanceSegmentationMasks(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _InstanceSegmentationMasks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("ISGM");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  masks(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new InstanceSegmentationMask()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  masksLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startInstanceSegmentationMasks(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addMasks(builder, masksOffset) {
    builder.addFieldOffset(3, masksOffset, 0);
  }
  static createMasksVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startMasksVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endInstanceSegmentationMasks(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishInstanceSegmentationMasksBuffer(builder, offset) {
    builder.finish(offset, "ISGM");
  }
  static finishSizePrefixedInstanceSegmentationMasksBuffer(builder, offset) {
    builder.finish(offset, "ISGM", true);
  }
  unpack() {
    return new InstanceSegmentationMasksT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.masks.bind(this), this.masksLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.masks = this.bb.createObjList(this.masks.bind(this), this.masksLength());
  }
};
var InstanceSegmentationMasksT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, masks = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.masks = masks;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const masks = InstanceSegmentationMasks.createMasksVector(builder, builder.createObjectOffsetList(this.masks));
    InstanceSegmentationMasks.startInstanceSegmentationMasks(builder);
    InstanceSegmentationMasks.addSchemaMajor(builder, this.schemaMajor);
    InstanceSegmentationMasks.addSchemaMinor(builder, this.schemaMinor);
    InstanceSegmentationMasks.addLayer(builder, layer2);
    InstanceSegmentationMasks.addMasks(builder, masks);
    return InstanceSegmentationMasks.endInstanceSegmentationMasks(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/embedding-metric.js
var EmbeddingMetric;
(function(EmbeddingMetric2) {
  EmbeddingMetric2[EmbeddingMetric2["Unspecified"] = 0] = "Unspecified";
  EmbeddingMetric2[EmbeddingMetric2["Cosine"] = 1] = "Cosine";
})(EmbeddingMetric || (EmbeddingMetric = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/embedding-space.js
var EmbeddingSpace = class _EmbeddingSpace {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsEmbeddingSpace(bb, obj) {
    return (obj || new _EmbeddingSpace()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsEmbeddingSpace(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _EmbeddingSpace()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  id(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  dimensions() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  metric() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : EmbeddingMetric.Unspecified;
  }
  static startEmbeddingSpace(builder) {
    builder.startObject(3);
  }
  static addId(builder, idOffset) {
    builder.addFieldOffset(0, idOffset, 0);
  }
  static addDimensions(builder, dimensions) {
    builder.addFieldInt32(1, dimensions, 0);
  }
  static addMetric(builder, metric) {
    builder.addFieldInt8(2, metric, EmbeddingMetric.Unspecified);
  }
  static endEmbeddingSpace(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createEmbeddingSpace(builder, idOffset, dimensions, metric) {
    _EmbeddingSpace.startEmbeddingSpace(builder);
    _EmbeddingSpace.addId(builder, idOffset);
    _EmbeddingSpace.addDimensions(builder, dimensions);
    _EmbeddingSpace.addMetric(builder, metric);
    return _EmbeddingSpace.endEmbeddingSpace(builder);
  }
  unpack() {
    return new EmbeddingSpaceT(this.id(), this.dimensions(), this.metric());
  }
  unpackTo(_o) {
    _o.id = this.id();
    _o.dimensions = this.dimensions();
    _o.metric = this.metric();
  }
};
var EmbeddingSpaceT = class {
  constructor(id = null, dimensions = 0, metric = EmbeddingMetric.Unspecified) {
    this.id = id;
    this.dimensions = dimensions;
    this.metric = metric;
  }
  pack(builder) {
    const id = this.id !== null ? builder.createString(this.id) : 0;
    return EmbeddingSpace.createEmbeddingSpace(builder, id, this.dimensions, this.metric);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-embedding.js
var ObjectEmbedding = class _ObjectEmbedding {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsObjectEmbedding(bb, obj) {
    return (obj || new _ObjectEmbedding()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsObjectEmbedding(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ObjectEmbedding()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  values(index) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb.__vector(this.bb_pos + offset) + index * 4) : 0;
  }
  valuesLength() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  valuesArray() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? new Float32Array(this.bb.bytes().buffer, this.bb.bytes().byteOffset + this.bb.__vector(this.bb_pos + offset), this.bb.__vector_len(this.bb_pos + offset)) : null;
  }
  space(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new EmbeddingSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  subjectId() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  static startObjectEmbedding(builder) {
    builder.startObject(4);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addValues(builder, valuesOffset) {
    builder.addFieldOffset(1, valuesOffset, 0);
  }
  static createValuesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addFloat32(data[i]);
    }
    return builder.endVector();
  }
  static startValuesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addSpace(builder, spaceOffset) {
    builder.addFieldOffset(2, spaceOffset, 0);
  }
  static addSubjectId(builder, subjectId) {
    builder.addFieldInt64(3, subjectId, null);
  }
  static endObjectEmbedding(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new ObjectEmbeddingT(this.object() !== null ? this.object().unpack() : null, this.bb.createScalarList(this.values.bind(this), this.valuesLength()), this.space() !== null ? this.space().unpack() : null, this.subjectId());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.values = this.bb.createScalarList(this.values.bind(this), this.valuesLength());
    _o.space = this.space() !== null ? this.space().unpack() : null;
    _o.subjectId = this.subjectId();
  }
};
var ObjectEmbeddingT = class {
  constructor(object = null, values = [], space = null, subjectId = null) {
    this.object = object;
    this.values = values;
    this.space = space;
    this.subjectId = subjectId;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const values = ObjectEmbedding.createValuesVector(builder, this.values);
    const space = this.space !== null ? this.space.pack(builder) : 0;
    ObjectEmbedding.startObjectEmbedding(builder);
    ObjectEmbedding.addObject(builder, object);
    ObjectEmbedding.addValues(builder, values);
    ObjectEmbedding.addSpace(builder, space);
    if (this.subjectId !== null)
      ObjectEmbedding.addSubjectId(builder, this.subjectId);
    return ObjectEmbedding.endObjectEmbedding(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-embeddings.js
var ObjectEmbeddings = class _ObjectEmbeddings {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsObjectEmbeddings(bb, obj) {
    return (obj || new _ObjectEmbeddings()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsObjectEmbeddings(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ObjectEmbeddings()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("EMBE");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  embeddings(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new ObjectEmbedding()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  embeddingsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startObjectEmbeddings(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addEmbeddings(builder, embeddingsOffset) {
    builder.addFieldOffset(3, embeddingsOffset, 0);
  }
  static createEmbeddingsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startEmbeddingsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endObjectEmbeddings(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishObjectEmbeddingsBuffer(builder, offset) {
    builder.finish(offset, "EMBE");
  }
  static finishSizePrefixedObjectEmbeddingsBuffer(builder, offset) {
    builder.finish(offset, "EMBE", true);
  }
  unpack() {
    return new ObjectEmbeddingsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.embeddings.bind(this), this.embeddingsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.embeddings = this.bb.createObjList(this.embeddings.bind(this), this.embeddingsLength());
  }
};
var ObjectEmbeddingsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, embeddings = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.embeddings = embeddings;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const embeddings = ObjectEmbeddings.createEmbeddingsVector(builder, builder.createObjectOffsetList(this.embeddings));
    ObjectEmbeddings.startObjectEmbeddings(builder);
    ObjectEmbeddings.addSchemaMajor(builder, this.schemaMajor);
    ObjectEmbeddings.addSchemaMinor(builder, this.schemaMinor);
    ObjectEmbeddings.addLayer(builder, layer2);
    ObjectEmbeddings.addEmbeddings(builder, embeddings);
    return ObjectEmbeddings.endObjectEmbeddings(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-association.js
var TrackAssociation = class _TrackAssociation {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTrackAssociation(bb, obj) {
    return (obj || new _TrackAssociation()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTrackAssociation(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TrackAssociation()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  kind() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : TrackAssociationKind.Unspecified;
  }
  score() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  static startTrackAssociation(builder) {
    builder.startObject(2);
  }
  static addKind(builder, kind) {
    builder.addFieldInt8(0, kind, TrackAssociationKind.Unspecified);
  }
  static addScore(builder, score) {
    builder.addFieldFloat32(1, score, null);
  }
  static endTrackAssociation(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createTrackAssociation(builder, kind, score) {
    _TrackAssociation.startTrackAssociation(builder);
    _TrackAssociation.addKind(builder, kind);
    if (score !== null)
      _TrackAssociation.addScore(builder, score);
    return _TrackAssociation.endTrackAssociation(builder);
  }
  unpack() {
    return new TrackAssociationT(this.kind(), this.score());
  }
  unpackTo(_o) {
    _o.kind = this.kind();
    _o.score = this.score();
  }
};
var TrackAssociationT = class {
  constructor(kind = TrackAssociationKind.Unspecified, score = null) {
    this.kind = kind;
    this.score = score;
  }
  pack(builder) {
    return TrackAssociation.createTrackAssociation(builder, this.kind, this.score);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-identity.js
var TrackIdentity = class _TrackIdentity {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTrackIdentity(bb, obj) {
    return (obj || new _TrackIdentity()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTrackIdentity(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TrackIdentity()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  trackerId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  sessionId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  trackId() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  static startTrackIdentity(builder) {
    builder.startObject(3);
  }
  static addTrackerId(builder, trackerIdOffset) {
    builder.addFieldOffset(0, trackerIdOffset, 0);
  }
  static addSessionId(builder, sessionIdOffset) {
    builder.addFieldOffset(1, sessionIdOffset, 0);
  }
  static addTrackId(builder, trackId) {
    builder.addFieldInt64(2, trackId, BigInt("0"));
  }
  static endTrackIdentity(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createTrackIdentity(builder, trackerIdOffset, sessionIdOffset, trackId) {
    _TrackIdentity.startTrackIdentity(builder);
    _TrackIdentity.addTrackerId(builder, trackerIdOffset);
    _TrackIdentity.addSessionId(builder, sessionIdOffset);
    _TrackIdentity.addTrackId(builder, trackId);
    return _TrackIdentity.endTrackIdentity(builder);
  }
  unpack() {
    return new TrackIdentityT(this.trackerId(), this.sessionId(), this.trackId());
  }
  unpackTo(_o) {
    _o.trackerId = this.trackerId();
    _o.sessionId = this.sessionId();
    _o.trackId = this.trackId();
  }
};
var TrackIdentityT = class {
  constructor(trackerId = null, sessionId = null, trackId = BigInt("0")) {
    this.trackerId = trackerId;
    this.sessionId = sessionId;
    this.trackId = trackId;
  }
  pack(builder) {
    const trackerId = this.trackerId !== null ? builder.createString(this.trackerId) : 0;
    const sessionId = this.sessionId !== null ? builder.createString(this.sessionId) : 0;
    return TrackIdentity.createTrackIdentity(builder, trackerId, sessionId, this.trackId);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/tracking-sample.js
var TrackingSample = class _TrackingSample {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTrackingSample(bb, obj) {
    return (obj || new _TrackingSample()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTrackingSample(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TrackingSample()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  frameIndex() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  elapsedMs() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  timeSource() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : TrackingTimeSource.Unspecified;
  }
  state() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : TrackObservationState.Unspecified;
  }
  static startTrackingSample(builder) {
    builder.startObject(4);
  }
  static addFrameIndex(builder, frameIndex2) {
    builder.addFieldInt64(0, frameIndex2, BigInt("0"));
  }
  static addElapsedMs(builder, elapsedMs) {
    builder.addFieldFloat64(1, elapsedMs, 0);
  }
  static addTimeSource(builder, timeSource) {
    builder.addFieldInt8(2, timeSource, TrackingTimeSource.Unspecified);
  }
  static addState(builder, state2) {
    builder.addFieldInt8(3, state2, TrackObservationState.Unspecified);
  }
  static endTrackingSample(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createTrackingSample(builder, frameIndex2, elapsedMs, timeSource, state2) {
    _TrackingSample.startTrackingSample(builder);
    _TrackingSample.addFrameIndex(builder, frameIndex2);
    _TrackingSample.addElapsedMs(builder, elapsedMs);
    _TrackingSample.addTimeSource(builder, timeSource);
    _TrackingSample.addState(builder, state2);
    return _TrackingSample.endTrackingSample(builder);
  }
  unpack() {
    return new TrackingSampleT(this.frameIndex(), this.elapsedMs(), this.timeSource(), this.state());
  }
  unpackTo(_o) {
    _o.frameIndex = this.frameIndex();
    _o.elapsedMs = this.elapsedMs();
    _o.timeSource = this.timeSource();
    _o.state = this.state();
  }
};
var TrackingSampleT = class {
  constructor(frameIndex2 = BigInt("0"), elapsedMs = 0, timeSource = TrackingTimeSource.Unspecified, state2 = TrackObservationState.Unspecified) {
    this.frameIndex = frameIndex2;
    this.elapsedMs = elapsedMs;
    this.timeSource = timeSource;
    this.state = state2;
  }
  pack(builder) {
    return TrackingSample.createTrackingSample(builder, this.frameIndex, this.elapsedMs, this.timeSource, this.state);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-track.js
var ObjectTrack = class _ObjectTrack {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsObjectTrack(bb, obj) {
    return (obj || new _ObjectTrack()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsObjectTrack(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ObjectTrack()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sourceId() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  identity(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new TrackIdentity()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  box(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new BoundingBox()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sourceConfidence() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  classId() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : null;
  }
  text(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  association(obj) {
    const offset = this.bb.__offset(this.bb_pos, 18);
    return offset ? (obj || new TrackAssociation()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sample(obj) {
    const offset = this.bb.__offset(this.bb_pos, 20);
    return offset ? (obj || new TrackingSample()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sourceFrameIndex() {
    const offset = this.bb.__offset(this.bb_pos, 22);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  static startObjectTrack(builder) {
    builder.startObject(10);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addSourceId(builder, sourceId) {
    builder.addFieldInt64(1, sourceId, null);
  }
  static addIdentity(builder, identityOffset) {
    builder.addFieldOffset(2, identityOffset, 0);
  }
  static addBox(builder, boxOffset) {
    builder.addFieldOffset(3, boxOffset, 0);
  }
  static addSourceConfidence(builder, sourceConfidence) {
    builder.addFieldFloat32(4, sourceConfidence, null);
  }
  static addClassId(builder, classId) {
    builder.addFieldInt32(5, classId, null);
  }
  static addText(builder, textOffset) {
    builder.addFieldOffset(6, textOffset, 0);
  }
  static addAssociation(builder, associationOffset) {
    builder.addFieldOffset(7, associationOffset, 0);
  }
  static addSample(builder, sampleOffset) {
    builder.addFieldOffset(8, sampleOffset, 0);
  }
  static addSourceFrameIndex(builder, sourceFrameIndex) {
    builder.addFieldInt64(9, sourceFrameIndex, null);
  }
  static endObjectTrack(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new ObjectTrackT(this.object() !== null ? this.object().unpack() : null, this.sourceId(), this.identity() !== null ? this.identity().unpack() : null, this.box() !== null ? this.box().unpack() : null, this.sourceConfidence(), this.classId(), this.text(), this.association() !== null ? this.association().unpack() : null, this.sample() !== null ? this.sample().unpack() : null, this.sourceFrameIndex());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.sourceId = this.sourceId();
    _o.identity = this.identity() !== null ? this.identity().unpack() : null;
    _o.box = this.box() !== null ? this.box().unpack() : null;
    _o.sourceConfidence = this.sourceConfidence();
    _o.classId = this.classId();
    _o.text = this.text();
    _o.association = this.association() !== null ? this.association().unpack() : null;
    _o.sample = this.sample() !== null ? this.sample().unpack() : null;
    _o.sourceFrameIndex = this.sourceFrameIndex();
  }
};
var ObjectTrackT = class {
  constructor(object = null, sourceId = null, identity = null, box = null, sourceConfidence = null, classId = null, text3 = null, association = null, sample = null, sourceFrameIndex = null) {
    this.object = object;
    this.sourceId = sourceId;
    this.identity = identity;
    this.box = box;
    this.sourceConfidence = sourceConfidence;
    this.classId = classId;
    this.text = text3;
    this.association = association;
    this.sample = sample;
    this.sourceFrameIndex = sourceFrameIndex;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const identity = this.identity !== null ? this.identity.pack(builder) : 0;
    const box = this.box !== null ? this.box.pack(builder) : 0;
    const text3 = this.text !== null ? builder.createString(this.text) : 0;
    const association = this.association !== null ? this.association.pack(builder) : 0;
    const sample = this.sample !== null ? this.sample.pack(builder) : 0;
    ObjectTrack.startObjectTrack(builder);
    ObjectTrack.addObject(builder, object);
    if (this.sourceId !== null)
      ObjectTrack.addSourceId(builder, this.sourceId);
    ObjectTrack.addIdentity(builder, identity);
    ObjectTrack.addBox(builder, box);
    if (this.sourceConfidence !== null)
      ObjectTrack.addSourceConfidence(builder, this.sourceConfidence);
    if (this.classId !== null)
      ObjectTrack.addClassId(builder, this.classId);
    ObjectTrack.addText(builder, text3);
    ObjectTrack.addAssociation(builder, association);
    ObjectTrack.addSample(builder, sample);
    if (this.sourceFrameIndex !== null)
      ObjectTrack.addSourceFrameIndex(builder, this.sourceFrameIndex);
    return ObjectTrack.endObjectTrack(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/object-tracks.js
var ObjectTracks = class _ObjectTracks {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsObjectTracks(bb, obj) {
    return (obj || new _ObjectTracks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsObjectTracks(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ObjectTracks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("TRKS");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  tracks(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new ObjectTrack()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  tracksLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  displayIdentity() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : true;
  }
  static startObjectTracks(builder) {
    builder.startObject(5);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addTracks(builder, tracksOffset) {
    builder.addFieldOffset(3, tracksOffset, 0);
  }
  static createTracksVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startTracksVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addDisplayIdentity(builder, displayIdentity) {
    builder.addFieldInt8(4, +displayIdentity, 1);
  }
  static endObjectTracks(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishObjectTracksBuffer(builder, offset) {
    builder.finish(offset, "TRKS");
  }
  static finishSizePrefixedObjectTracksBuffer(builder, offset) {
    builder.finish(offset, "TRKS", true);
  }
  unpack() {
    return new ObjectTracksT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.tracks.bind(this), this.tracksLength()), this.displayIdentity());
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.tracks = this.bb.createObjList(this.tracks.bind(this), this.tracksLength());
    _o.displayIdentity = this.displayIdentity();
  }
};
var ObjectTracksT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, tracks = [], displayIdentity = true) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.tracks = tracks;
    this.displayIdentity = displayIdentity;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const tracks = ObjectTracks.createTracksVector(builder, builder.createObjectOffsetList(this.tracks));
    ObjectTracks.startObjectTracks(builder);
    ObjectTracks.addSchemaMajor(builder, this.schemaMajor);
    ObjectTracks.addSchemaMinor(builder, this.schemaMinor);
    ObjectTracks.addLayer(builder, layer2);
    ObjectTracks.addTracks(builder, tracks);
    ObjectTracks.addDisplayIdentity(builder, this.displayIdentity);
    return ObjectTracks.endObjectTracks(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/frame-rate.js
var FrameRate = class _FrameRate {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsFrameRate(bb, obj) {
    return (obj || new _FrameRate()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsFrameRate(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _FrameRate()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  fps() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : null;
  }
  static startFrameRate(builder) {
    builder.startObject(1);
  }
  static addFps(builder, fps) {
    builder.addFieldFloat64(0, fps, null);
  }
  static endFrameRate(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createFrameRate(builder, fps) {
    _FrameRate.startFrameRate(builder);
    if (fps !== null)
      _FrameRate.addFps(builder, fps);
    return _FrameRate.endFrameRate(builder);
  }
  unpack() {
    return new FrameRateT(this.fps());
  }
  unpackTo(_o) {
    _o.fps = this.fps();
  }
};
var FrameRateT = class {
  constructor(fps = null) {
    this.fps = fps;
  }
  pack(builder) {
    return FrameRate.createFrameRate(builder, this.fps);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/scope-timing.js
var ScopeTiming = class _ScopeTiming {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsScopeTiming(bb, obj) {
    return (obj || new _ScopeTiming()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsScopeTiming(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ScopeTiming()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  name(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  meanMs() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : null;
  }
  p95Ms() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : null;
  }
  scopeId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startScopeTiming(builder) {
    builder.startObject(4);
  }
  static addName(builder, nameOffset) {
    builder.addFieldOffset(0, nameOffset, 0);
  }
  static addMeanMs(builder, meanMs) {
    builder.addFieldFloat64(1, meanMs, null);
  }
  static addP95Ms(builder, p95Ms) {
    builder.addFieldFloat64(2, p95Ms, null);
  }
  static addScopeId(builder, scopeIdOffset) {
    builder.addFieldOffset(3, scopeIdOffset, 0);
  }
  static endScopeTiming(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createScopeTiming(builder, nameOffset, meanMs, p95Ms, scopeIdOffset) {
    _ScopeTiming.startScopeTiming(builder);
    _ScopeTiming.addName(builder, nameOffset);
    if (meanMs !== null)
      _ScopeTiming.addMeanMs(builder, meanMs);
    if (p95Ms !== null)
      _ScopeTiming.addP95Ms(builder, p95Ms);
    _ScopeTiming.addScopeId(builder, scopeIdOffset);
    return _ScopeTiming.endScopeTiming(builder);
  }
  unpack() {
    return new ScopeTimingT(this.name(), this.meanMs(), this.p95Ms(), this.scopeId());
  }
  unpackTo(_o) {
    _o.name = this.name();
    _o.meanMs = this.meanMs();
    _o.p95Ms = this.p95Ms();
    _o.scopeId = this.scopeId();
  }
};
var ScopeTimingT = class {
  constructor(name = null, meanMs = null, p95Ms = null, scopeId = null) {
    this.name = name;
    this.meanMs = meanMs;
    this.p95Ms = p95Ms;
    this.scopeId = scopeId;
  }
  pack(builder) {
    const name = this.name !== null ? builder.createString(this.name) : 0;
    const scopeId = this.scopeId !== null ? builder.createString(this.scopeId) : 0;
    return ScopeTiming.createScopeTiming(builder, name, this.meanMs, this.p95Ms, scopeId);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/performance-measurements.js
var PerformanceMeasurements = class _PerformanceMeasurements {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPerformanceMeasurements(bb, obj) {
    return (obj || new _PerformanceMeasurements()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPerformanceMeasurements(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PerformanceMeasurements()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("PMET");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  pixelFormat(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  timings(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new ScopeTiming()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  timingsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  frameRate(obj) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? (obj || new FrameRate()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  producer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? (obj || new ProducerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startPerformanceMeasurements(builder) {
    builder.startObject(6);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addPixelFormat(builder, pixelFormatOffset) {
    builder.addFieldOffset(2, pixelFormatOffset, 0);
  }
  static addTimings(builder, timingsOffset) {
    builder.addFieldOffset(3, timingsOffset, 0);
  }
  static createTimingsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startTimingsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addFrameRate(builder, frameRateOffset) {
    builder.addFieldOffset(4, frameRateOffset, 0);
  }
  static addProducer(builder, producerOffset) {
    builder.addFieldOffset(5, producerOffset, 0);
  }
  static endPerformanceMeasurements(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishPerformanceMeasurementsBuffer(builder, offset) {
    builder.finish(offset, "PMET");
  }
  static finishSizePrefixedPerformanceMeasurementsBuffer(builder, offset) {
    builder.finish(offset, "PMET", true);
  }
  unpack() {
    return new PerformanceMeasurementsT(this.schemaMajor(), this.schemaMinor(), this.pixelFormat(), this.bb.createObjList(this.timings.bind(this), this.timingsLength()), this.frameRate() !== null ? this.frameRate().unpack() : null, this.producer() !== null ? this.producer().unpack() : null);
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.pixelFormat = this.pixelFormat();
    _o.timings = this.bb.createObjList(this.timings.bind(this), this.timingsLength());
    _o.frameRate = this.frameRate() !== null ? this.frameRate().unpack() : null;
    _o.producer = this.producer() !== null ? this.producer().unpack() : null;
  }
};
var PerformanceMeasurementsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, pixelFormat = null, timings = [], frameRate = null, producer = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.pixelFormat = pixelFormat;
    this.timings = timings;
    this.frameRate = frameRate;
    this.producer = producer;
  }
  pack(builder) {
    const pixelFormat = this.pixelFormat !== null ? builder.createString(this.pixelFormat) : 0;
    const timings = PerformanceMeasurements.createTimingsVector(builder, builder.createObjectOffsetList(this.timings));
    const frameRate = this.frameRate !== null ? this.frameRate.pack(builder) : 0;
    const producer = this.producer !== null ? this.producer.pack(builder) : 0;
    PerformanceMeasurements.startPerformanceMeasurements(builder);
    PerformanceMeasurements.addSchemaMajor(builder, this.schemaMajor);
    PerformanceMeasurements.addSchemaMinor(builder, this.schemaMinor);
    PerformanceMeasurements.addPixelFormat(builder, pixelFormat);
    PerformanceMeasurements.addTimings(builder, timings);
    PerformanceMeasurements.addFrameRate(builder, frameRate);
    PerformanceMeasurements.addProducer(builder, producer);
    return PerformanceMeasurements.endPerformanceMeasurements(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/person-presence-result.js
var PersonPresenceResult = class _PersonPresenceResult {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPersonPresenceResult(bb, obj) {
    return (obj || new _PersonPresenceResult()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPersonPresenceResult(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PersonPresenceResult()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  personPresent() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : false;
  }
  yesScore() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  noScore() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  static startPersonPresenceResult(builder) {
    builder.startObject(3);
  }
  static addPersonPresent(builder, personPresent) {
    builder.addFieldInt8(0, +personPresent, 0);
  }
  static addYesScore(builder, yesScore) {
    builder.addFieldFloat32(1, yesScore, null);
  }
  static addNoScore(builder, noScore) {
    builder.addFieldFloat32(2, noScore, null);
  }
  static endPersonPresenceResult(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createPersonPresenceResult(builder, personPresent, yesScore, noScore) {
    _PersonPresenceResult.startPersonPresenceResult(builder);
    _PersonPresenceResult.addPersonPresent(builder, personPresent);
    if (yesScore !== null)
      _PersonPresenceResult.addYesScore(builder, yesScore);
    if (noScore !== null)
      _PersonPresenceResult.addNoScore(builder, noScore);
    return _PersonPresenceResult.endPersonPresenceResult(builder);
  }
  unpack() {
    return new PersonPresenceResultT(this.personPresent(), this.yesScore(), this.noScore());
  }
  unpackTo(_o) {
    _o.personPresent = this.personPresent();
    _o.yesScore = this.yesScore();
    _o.noScore = this.noScore();
  }
};
var PersonPresenceResultT = class {
  constructor(personPresent = false, yesScore = null, noScore = null) {
    this.personPresent = personPresent;
    this.yesScore = yesScore;
    this.noScore = noScore;
  }
  pack(builder) {
    return PersonPresenceResult.createPersonPresenceResult(builder, this.personPresent, this.yesScore, this.noScore);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/person-presence.js
var PersonPresence = class _PersonPresence {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPersonPresence(bb, obj) {
    return (obj || new _PersonPresence()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPersonPresence(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PersonPresence()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  result(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new PersonPresenceResult()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  subjectId() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  observedImage(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new ImageSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startPersonPresence(builder) {
    builder.startObject(4);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addResult(builder, resultOffset) {
    builder.addFieldOffset(1, resultOffset, 0);
  }
  static addSubjectId(builder, subjectId) {
    builder.addFieldInt64(2, subjectId, null);
  }
  static addObservedImage(builder, observedImageOffset) {
    builder.addFieldOffset(3, observedImageOffset, 0);
  }
  static endPersonPresence(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new PersonPresenceT(this.object() !== null ? this.object().unpack() : null, this.result() !== null ? this.result().unpack() : null, this.subjectId(), this.observedImage() !== null ? this.observedImage().unpack() : null);
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.result = this.result() !== null ? this.result().unpack() : null;
    _o.subjectId = this.subjectId();
    _o.observedImage = this.observedImage() !== null ? this.observedImage().unpack() : null;
  }
};
var PersonPresenceT = class {
  constructor(object = null, result = null, subjectId = null, observedImage = null) {
    this.object = object;
    this.result = result;
    this.subjectId = subjectId;
    this.observedImage = observedImage;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const result = this.result !== null ? this.result.pack(builder) : 0;
    const observedImage = this.observedImage != null ? this.observedImage.pack(builder) : 0;
    PersonPresence.startPersonPresence(builder);
    PersonPresence.addObject(builder, object);
    PersonPresence.addResult(builder, result);
    if (this.subjectId !== null)
      PersonPresence.addSubjectId(builder, this.subjectId);
    PersonPresence.addObservedImage(builder, observedImage);
    return PersonPresence.endPersonPresence(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/person-presences.js
var PersonPresences = class _PersonPresences {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPersonPresences(bb, obj) {
    return (obj || new _PersonPresences()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPersonPresences(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PersonPresences()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("PPRS");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  presences(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new PersonPresence()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  presencesLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startPersonPresences(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addPresences(builder, presencesOffset) {
    builder.addFieldOffset(3, presencesOffset, 0);
  }
  static createPresencesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startPresencesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endPersonPresences(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishPersonPresencesBuffer(builder, offset) {
    builder.finish(offset, "PPRS");
  }
  static finishSizePrefixedPersonPresencesBuffer(builder, offset) {
    builder.finish(offset, "PPRS", true);
  }
  unpack() {
    return new PersonPresencesT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.presences.bind(this), this.presencesLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.presences = this.bb.createObjList(this.presences.bind(this), this.presencesLength());
  }
};
var PersonPresencesT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, presences = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.presences = presences;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const presences = PersonPresences.createPresencesVector(builder, builder.createObjectOffsetList(this.presences));
    PersonPresences.startPersonPresences(builder);
    PersonPresences.addSchemaMajor(builder, this.schemaMajor);
    PersonPresences.addSchemaMinor(builder, this.schemaMinor);
    PersonPresences.addLayer(builder, layer2);
    PersonPresences.addPresences(builder, presences);
    return PersonPresences.endPersonPresences(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/pitch-estimate.js
var PitchEstimate = class _PitchEstimate {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPitchEstimate(bb, obj) {
    return (obj || new _PitchEstimate()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPitchEstimate(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PitchEstimate()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  frequencyHz() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  periodicity() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  voiced() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : null;
  }
  windowStartSample() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowEndSample() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowStartTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  windowEndTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 18);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  discontinuity() {
    const offset = this.bb.__offset(this.bb_pos, 20);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : false;
  }
  static startPitchEstimate(builder) {
    builder.startObject(9);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addFrequencyHz(builder, frequencyHz) {
    builder.addFieldFloat32(1, frequencyHz, null);
  }
  static addPeriodicity(builder, periodicity) {
    builder.addFieldFloat32(2, periodicity, null);
  }
  static addVoiced(builder, voiced) {
    builder.addFieldInt8(3, +voiced, null);
  }
  static addWindowStartSample(builder, windowStartSample) {
    builder.addFieldInt64(4, windowStartSample, BigInt("0"));
  }
  static addWindowEndSample(builder, windowEndSample) {
    builder.addFieldInt64(5, windowEndSample, BigInt("0"));
  }
  static addWindowStartTsNs(builder, windowStartTsNs) {
    builder.addFieldInt64(6, windowStartTsNs, null);
  }
  static addWindowEndTsNs(builder, windowEndTsNs) {
    builder.addFieldInt64(7, windowEndTsNs, null);
  }
  static addDiscontinuity(builder, discontinuity) {
    builder.addFieldInt8(8, +discontinuity, 0);
  }
  static endPitchEstimate(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createPitchEstimate(builder, objectOffset, frequencyHz, periodicity, voiced, windowStartSample, windowEndSample, windowStartTsNs, windowEndTsNs, discontinuity) {
    _PitchEstimate.startPitchEstimate(builder);
    _PitchEstimate.addObject(builder, objectOffset);
    if (frequencyHz !== null)
      _PitchEstimate.addFrequencyHz(builder, frequencyHz);
    if (periodicity !== null)
      _PitchEstimate.addPeriodicity(builder, periodicity);
    if (voiced !== null)
      _PitchEstimate.addVoiced(builder, voiced);
    _PitchEstimate.addWindowStartSample(builder, windowStartSample);
    _PitchEstimate.addWindowEndSample(builder, windowEndSample);
    if (windowStartTsNs !== null)
      _PitchEstimate.addWindowStartTsNs(builder, windowStartTsNs);
    if (windowEndTsNs !== null)
      _PitchEstimate.addWindowEndTsNs(builder, windowEndTsNs);
    _PitchEstimate.addDiscontinuity(builder, discontinuity);
    return _PitchEstimate.endPitchEstimate(builder);
  }
  unpack() {
    return new PitchEstimateT(this.object() !== null ? this.object().unpack() : null, this.frequencyHz(), this.periodicity(), this.voiced(), this.windowStartSample(), this.windowEndSample(), this.windowStartTsNs(), this.windowEndTsNs(), this.discontinuity());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.frequencyHz = this.frequencyHz();
    _o.periodicity = this.periodicity();
    _o.voiced = this.voiced();
    _o.windowStartSample = this.windowStartSample();
    _o.windowEndSample = this.windowEndSample();
    _o.windowStartTsNs = this.windowStartTsNs();
    _o.windowEndTsNs = this.windowEndTsNs();
    _o.discontinuity = this.discontinuity();
  }
};
var PitchEstimateT = class {
  constructor(object = null, frequencyHz = null, periodicity = null, voiced = null, windowStartSample = BigInt("0"), windowEndSample = BigInt("0"), windowStartTsNs = null, windowEndTsNs = null, discontinuity = false) {
    this.object = object;
    this.frequencyHz = frequencyHz;
    this.periodicity = periodicity;
    this.voiced = voiced;
    this.windowStartSample = windowStartSample;
    this.windowEndSample = windowEndSample;
    this.windowStartTsNs = windowStartTsNs;
    this.windowEndTsNs = windowEndTsNs;
    this.discontinuity = discontinuity;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    return PitchEstimate.createPitchEstimate(builder, object, this.frequencyHz, this.periodicity, this.voiced, this.windowStartSample, this.windowEndSample, this.windowStartTsNs, this.windowEndTsNs, this.discontinuity);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/pitch-estimates.js
var PitchEstimates = class _PitchEstimates {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPitchEstimates(bb, obj) {
    return (obj || new _PitchEstimates()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPitchEstimates(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PitchEstimates()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("PTCH");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  estimates(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new PitchEstimate()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  estimatesLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startPitchEstimates(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addEstimates(builder, estimatesOffset) {
    builder.addFieldOffset(3, estimatesOffset, 0);
  }
  static createEstimatesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startEstimatesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endPitchEstimates(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishPitchEstimatesBuffer(builder, offset) {
    builder.finish(offset, "PTCH");
  }
  static finishSizePrefixedPitchEstimatesBuffer(builder, offset) {
    builder.finish(offset, "PTCH", true);
  }
  unpack() {
    return new PitchEstimatesT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.estimates.bind(this), this.estimatesLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.estimates = this.bb.createObjList(this.estimates.bind(this), this.estimatesLength());
  }
};
var PitchEstimatesT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, estimates = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.estimates = estimates;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const estimates = PitchEstimates.createEstimatesVector(builder, builder.createObjectOffsetList(this.estimates));
    PitchEstimates.startPitchEstimates(builder);
    PitchEstimates.addSchemaMajor(builder, this.schemaMajor);
    PitchEstimates.addSchemaMinor(builder, this.schemaMinor);
    PitchEstimates.addLayer(builder, layer2);
    PitchEstimates.addEstimates(builder, estimates);
    return PitchEstimates.endPitchEstimates(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-object-match.js
var PromptObjectMatch = class _PromptObjectMatch {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPromptObjectMatch(bb, obj) {
    return (obj || new _PromptObjectMatch()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPromptObjectMatch(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PromptObjectMatch()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  objectId() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  groupId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startPromptObjectMatch(builder) {
    builder.startObject(2);
  }
  static addObjectId(builder, objectId2) {
    builder.addFieldInt64(0, objectId2, BigInt("0"));
  }
  static addGroupId(builder, groupIdOffset) {
    builder.addFieldOffset(1, groupIdOffset, 0);
  }
  static endPromptObjectMatch(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createPromptObjectMatch(builder, objectId2, groupIdOffset) {
    _PromptObjectMatch.startPromptObjectMatch(builder);
    _PromptObjectMatch.addObjectId(builder, objectId2);
    _PromptObjectMatch.addGroupId(builder, groupIdOffset);
    return _PromptObjectMatch.endPromptObjectMatch(builder);
  }
  unpack() {
    return new PromptObjectMatchT(this.objectId(), this.groupId());
  }
  unpackTo(_o) {
    _o.objectId = this.objectId();
    _o.groupId = this.groupId();
  }
};
var PromptObjectMatchT = class {
  constructor(objectId2 = BigInt("0"), groupId = null) {
    this.objectId = objectId2;
    this.groupId = groupId;
  }
  pack(builder) {
    const groupId = this.groupId !== null ? builder.createString(this.groupId) : 0;
    return PromptObjectMatch.createPromptObjectMatch(builder, this.objectId, groupId);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-association.js
var PromptAssociation = class _PromptAssociation {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPromptAssociation(bb, obj) {
    return (obj || new _PromptAssociation()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPromptAssociation(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PromptAssociation()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("PRAS");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  request(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new RequestEnvelope()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  sessionId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  parentId() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  matches(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? (obj || new PromptObjectMatch()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  matchesLength() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startPromptAssociation(builder) {
    builder.startObject(7);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addRequest(builder, requestOffset) {
    builder.addFieldOffset(3, requestOffset, 0);
  }
  static addSessionId(builder, sessionIdOffset) {
    builder.addFieldOffset(4, sessionIdOffset, 0);
  }
  static addParentId(builder, parentId) {
    builder.addFieldInt64(5, parentId, BigInt("0"));
  }
  static addMatches(builder, matchesOffset) {
    builder.addFieldOffset(6, matchesOffset, 0);
  }
  static createMatchesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startMatchesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endPromptAssociation(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishPromptAssociationBuffer(builder, offset) {
    builder.finish(offset, "PRAS");
  }
  static finishSizePrefixedPromptAssociationBuffer(builder, offset) {
    builder.finish(offset, "PRAS", true);
  }
  unpack() {
    return new PromptAssociationT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.request() !== null ? this.request().unpack() : null, this.sessionId(), this.parentId(), this.bb.createObjList(this.matches.bind(this), this.matchesLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.request = this.request() !== null ? this.request().unpack() : null;
    _o.sessionId = this.sessionId();
    _o.parentId = this.parentId();
    _o.matches = this.bb.createObjList(this.matches.bind(this), this.matchesLength());
  }
};
var PromptAssociationT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, request3 = null, sessionId = null, parentId = BigInt("0"), matches = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.request = request3;
    this.sessionId = sessionId;
    this.parentId = parentId;
    this.matches = matches;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const request3 = this.request !== null ? this.request.pack(builder) : 0;
    const sessionId = this.sessionId !== null ? builder.createString(this.sessionId) : 0;
    const matches = PromptAssociation.createMatchesVector(builder, builder.createObjectOffsetList(this.matches));
    PromptAssociation.startPromptAssociation(builder);
    PromptAssociation.addSchemaMajor(builder, this.schemaMajor);
    PromptAssociation.addSchemaMinor(builder, this.schemaMinor);
    PromptAssociation.addLayer(builder, layer2);
    PromptAssociation.addRequest(builder, request3);
    PromptAssociation.addSessionId(builder, sessionId);
    PromptAssociation.addParentId(builder, this.parentId);
    PromptAssociation.addMatches(builder, matches);
    return PromptAssociation.endPromptAssociation(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/scoped-person-presences.js
var ScopedPersonPresences = class _ScopedPersonPresences {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsScopedPersonPresences(bb, obj) {
    return (obj || new _ScopedPersonPresences()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsScopedPersonPresences(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _ScopedPersonPresences()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("SPRS");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  presences(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new PersonPresence()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  presencesLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startScopedPersonPresences(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addPresences(builder, presencesOffset) {
    builder.addFieldOffset(3, presencesOffset, 0);
  }
  static createPresencesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startPresencesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endScopedPersonPresences(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishScopedPersonPresencesBuffer(builder, offset) {
    builder.finish(offset, "SPRS");
  }
  static finishSizePrefixedScopedPersonPresencesBuffer(builder, offset) {
    builder.finish(offset, "SPRS", true);
  }
  unpack() {
    return new ScopedPersonPresencesT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.presences.bind(this), this.presencesLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.presences = this.bb.createObjList(this.presences.bind(this), this.presencesLength());
  }
};
var ScopedPersonPresencesT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, presences = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.presences = presences;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const presences = ScopedPersonPresences.createPresencesVector(builder, builder.createObjectOffsetList(this.presences));
    ScopedPersonPresences.startScopedPersonPresences(builder);
    ScopedPersonPresences.addSchemaMajor(builder, this.schemaMajor);
    ScopedPersonPresences.addSchemaMinor(builder, this.schemaMinor);
    ScopedPersonPresences.addLayer(builder, layer2);
    ScopedPersonPresences.addPresences(builder, presences);
    return ScopedPersonPresences.endScopedPersonPresences(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/opacity-meaning.js
var OpacityMeaning;
(function(OpacityMeaning2) {
  OpacityMeaning2[OpacityMeaning2["Unspecified"] = 0] = "Unspecified";
  OpacityMeaning2[OpacityMeaning2["BackgroundOpacity"] = 1] = "BackgroundOpacity";
  OpacityMeaning2[OpacityMeaning2["RegionOpacity"] = 2] = "RegionOpacity";
})(OpacityMeaning || (OpacityMeaning = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/segmentation-mask.js
var SegmentationMask = class _SegmentationMask {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsSegmentationMask(bb, obj) {
    return (obj || new _SegmentationMask()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsSegmentationMask(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _SegmentationMask()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  bitmap(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new BitmapData()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  meaning() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : OpacityMeaning.Unspecified;
  }
  static startSegmentationMask(builder) {
    builder.startObject(3);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addBitmap(builder, bitmapOffset) {
    builder.addFieldOffset(1, bitmapOffset, 0);
  }
  static addMeaning(builder, meaning) {
    builder.addFieldInt8(2, meaning, OpacityMeaning.Unspecified);
  }
  static endSegmentationMask(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new SegmentationMaskT(this.object() !== null ? this.object().unpack() : null, this.bitmap() !== null ? this.bitmap().unpack() : null, this.meaning());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.bitmap = this.bitmap() !== null ? this.bitmap().unpack() : null;
    _o.meaning = this.meaning();
  }
};
var SegmentationMaskT = class {
  constructor(object = null, bitmap = null, meaning = OpacityMeaning.Unspecified) {
    this.object = object;
    this.bitmap = bitmap;
    this.meaning = meaning;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const bitmap = this.bitmap !== null ? this.bitmap.pack(builder) : 0;
    SegmentationMask.startSegmentationMask(builder);
    SegmentationMask.addObject(builder, object);
    SegmentationMask.addBitmap(builder, bitmap);
    SegmentationMask.addMeaning(builder, this.meaning);
    return SegmentationMask.endSegmentationMask(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/segmentation-masks.js
var SegmentationMasks = class _SegmentationMasks {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsSegmentationMasks(bb, obj) {
    return (obj || new _SegmentationMasks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsSegmentationMasks(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _SegmentationMasks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("SGMS");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  masks(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new SegmentationMask()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  masksLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startSegmentationMasks(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addMasks(builder, masksOffset) {
    builder.addFieldOffset(3, masksOffset, 0);
  }
  static createMasksVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startMasksVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endSegmentationMasks(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishSegmentationMasksBuffer(builder, offset) {
    builder.finish(offset, "SGMS");
  }
  static finishSizePrefixedSegmentationMasksBuffer(builder, offset) {
    builder.finish(offset, "SGMS", true);
  }
  unpack() {
    return new SegmentationMasksT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.masks.bind(this), this.masksLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.masks = this.bb.createObjList(this.masks.bind(this), this.masksLength());
  }
};
var SegmentationMasksT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, masks = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.masks = masks;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const masks = SegmentationMasks.createMasksVector(builder, builder.createObjectOffsetList(this.masks));
    SegmentationMasks.startSegmentationMasks(builder);
    SegmentationMasks.addSchemaMajor(builder, this.schemaMajor);
    SegmentationMasks.addSchemaMinor(builder, this.schemaMinor);
    SegmentationMasks.addLayer(builder, layer2);
    SegmentationMasks.addMasks(builder, masks);
    return SegmentationMasks.endSegmentationMasks(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/semantic-segmentation-mask.js
var SemanticSegmentationMask = class _SemanticSegmentationMask {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsSemanticSegmentationMask(bb, obj) {
    return (obj || new _SemanticSegmentationMask()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsSemanticSegmentationMask(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _SemanticSegmentationMask()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  bitmap(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new BitmapData()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  labelSet(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  voidValue() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : null;
  }
  static startSemanticSegmentationMask(builder) {
    builder.startObject(4);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addBitmap(builder, bitmapOffset) {
    builder.addFieldOffset(1, bitmapOffset, 0);
  }
  static addLabelSet(builder, labelSetOffset) {
    builder.addFieldOffset(2, labelSetOffset, 0);
  }
  static addVoidValue(builder, voidValue) {
    builder.addFieldInt32(3, voidValue, null);
  }
  static endSemanticSegmentationMask(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new SemanticSegmentationMaskT(this.object() !== null ? this.object().unpack() : null, this.bitmap() !== null ? this.bitmap().unpack() : null, this.labelSet(), this.voidValue());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.bitmap = this.bitmap() !== null ? this.bitmap().unpack() : null;
    _o.labelSet = this.labelSet();
    _o.voidValue = this.voidValue();
  }
};
var SemanticSegmentationMaskT = class {
  constructor(object = null, bitmap = null, labelSet = null, voidValue = null) {
    this.object = object;
    this.bitmap = bitmap;
    this.labelSet = labelSet;
    this.voidValue = voidValue;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const bitmap = this.bitmap !== null ? this.bitmap.pack(builder) : 0;
    const labelSet = this.labelSet !== null ? builder.createString(this.labelSet) : 0;
    SemanticSegmentationMask.startSemanticSegmentationMask(builder);
    SemanticSegmentationMask.addObject(builder, object);
    SemanticSegmentationMask.addBitmap(builder, bitmap);
    SemanticSegmentationMask.addLabelSet(builder, labelSet);
    if (this.voidValue !== null)
      SemanticSegmentationMask.addVoidValue(builder, this.voidValue);
    return SemanticSegmentationMask.endSemanticSegmentationMask(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/semantic-segmentation-masks.js
var SemanticSegmentationMasks = class _SemanticSegmentationMasks {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsSemanticSegmentationMasks(bb, obj) {
    return (obj || new _SemanticSegmentationMasks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsSemanticSegmentationMasks(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _SemanticSegmentationMasks()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("SSGM");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  masks(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new SemanticSegmentationMask()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  masksLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startSemanticSegmentationMasks(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addMasks(builder, masksOffset) {
    builder.addFieldOffset(3, masksOffset, 0);
  }
  static createMasksVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startMasksVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endSemanticSegmentationMasks(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishSemanticSegmentationMasksBuffer(builder, offset) {
    builder.finish(offset, "SSGM");
  }
  static finishSizePrefixedSemanticSegmentationMasksBuffer(builder, offset) {
    builder.finish(offset, "SSGM", true);
  }
  unpack() {
    return new SemanticSegmentationMasksT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.masks.bind(this), this.masksLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.masks = this.bb.createObjList(this.masks.bind(this), this.masksLength());
  }
};
var SemanticSegmentationMasksT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, masks = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.masks = masks;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const masks = SemanticSegmentationMasks.createMasksVector(builder, builder.createObjectOffsetList(this.masks));
    SemanticSegmentationMasks.startSemanticSegmentationMasks(builder);
    SemanticSegmentationMasks.addSchemaMajor(builder, this.schemaMajor);
    SemanticSegmentationMasks.addSchemaMinor(builder, this.schemaMinor);
    SemanticSegmentationMasks.addLayer(builder, layer2);
    SemanticSegmentationMasks.addMasks(builder, masks);
    return SemanticSegmentationMasks.endSemanticSegmentationMasks(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/text-prompt-group.js
var TextPromptGroup = class _TextPromptGroup {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTextPromptGroup(bb, obj) {
    return (obj || new _TextPromptGroup()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTextPromptGroup(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TextPromptGroup()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  groupId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  description(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  displayName(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  static startTextPromptGroup(builder) {
    builder.startObject(3);
  }
  static addGroupId(builder, groupIdOffset) {
    builder.addFieldOffset(0, groupIdOffset, 0);
  }
  static addDescription(builder, descriptionOffset) {
    builder.addFieldOffset(1, descriptionOffset, 0);
  }
  static addDisplayName(builder, displayNameOffset) {
    builder.addFieldOffset(2, displayNameOffset, 0);
  }
  static endTextPromptGroup(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createTextPromptGroup(builder, groupIdOffset, descriptionOffset, displayNameOffset) {
    _TextPromptGroup.startTextPromptGroup(builder);
    _TextPromptGroup.addGroupId(builder, groupIdOffset);
    _TextPromptGroup.addDescription(builder, descriptionOffset);
    _TextPromptGroup.addDisplayName(builder, displayNameOffset);
    return _TextPromptGroup.endTextPromptGroup(builder);
  }
  unpack() {
    return new TextPromptGroupT(this.groupId(), this.description(), this.displayName());
  }
  unpackTo(_o) {
    _o.groupId = this.groupId();
    _o.description = this.description();
    _o.displayName = this.displayName();
  }
};
var TextPromptGroupT = class {
  constructor(groupId = null, description = null, displayName = null) {
    this.groupId = groupId;
    this.description = description;
    this.displayName = displayName;
  }
  pack(builder) {
    const groupId = this.groupId !== null ? builder.createString(this.groupId) : 0;
    const description = this.description !== null ? builder.createString(this.description) : 0;
    const displayName = this.displayName !== null ? builder.createString(this.displayName) : 0;
    return TextPromptGroup.createTextPromptGroup(builder, groupId, description, displayName);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/text-prompt-payload.js
var TextPromptPayload = class _TextPromptPayload {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTextPromptPayload(bb, obj) {
    return (obj || new _TextPromptPayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTextPromptPayload(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TextPromptPayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  groups(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new TextPromptGroup()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  groupsLength() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startTextPromptPayload(builder) {
    builder.startObject(1);
  }
  static addGroups(builder, groupsOffset) {
    builder.addFieldOffset(0, groupsOffset, 0);
  }
  static createGroupsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startGroupsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endTextPromptPayload(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createTextPromptPayload(builder, groupsOffset) {
    _TextPromptPayload.startTextPromptPayload(builder);
    _TextPromptPayload.addGroups(builder, groupsOffset);
    return _TextPromptPayload.endTextPromptPayload(builder);
  }
  unpack() {
    return new TextPromptPayloadT(this.bb.createObjList(this.groups.bind(this), this.groupsLength()));
  }
  unpackTo(_o) {
    _o.groups = this.bb.createObjList(this.groups.bind(this), this.groupsLength());
  }
};
var TextPromptPayloadT = class {
  constructor(groups = []) {
    this.groups = groups;
  }
  pack(builder) {
    const groups = TextPromptPayload.createGroupsVector(builder, builder.createObjectOffsetList(this.groups));
    return TextPromptPayload.createTextPromptPayload(builder, groups);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/text-prompt-inputs.js
var TextPromptInputs = class _TextPromptInputs {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTextPromptInputs(bb, obj) {
    return (obj || new _TextPromptInputs()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTextPromptInputs(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TextPromptInputs()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("TPRM");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  request(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new RequestEnvelope()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  payload(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new TextPromptPayload()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startTextPromptInputs(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addRequest(builder, requestOffset) {
    builder.addFieldOffset(2, requestOffset, 0);
  }
  static addPayload(builder, payloadOffset) {
    builder.addFieldOffset(3, payloadOffset, 0);
  }
  static endTextPromptInputs(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishTextPromptInputsBuffer(builder, offset) {
    builder.finish(offset, "TPRM");
  }
  static finishSizePrefixedTextPromptInputsBuffer(builder, offset) {
    builder.finish(offset, "TPRM", true);
  }
  unpack() {
    return new TextPromptInputsT(this.schemaMajor(), this.schemaMinor(), this.request() !== null ? this.request().unpack() : null, this.payload() !== null ? this.payload().unpack() : null);
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.request = this.request() !== null ? this.request().unpack() : null;
    _o.payload = this.payload() !== null ? this.payload().unpack() : null;
  }
};
var TextPromptInputsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, request3 = null, payload = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.request = request3;
    this.payload = payload;
  }
  pack(builder) {
    const request3 = this.request !== null ? this.request.pack(builder) : 0;
    const payload = this.payload !== null ? this.payload.pack(builder) : 0;
    TextPromptInputs.startTextPromptInputs(builder);
    TextPromptInputs.addSchemaMajor(builder, this.schemaMajor);
    TextPromptInputs.addSchemaMinor(builder, this.schemaMinor);
    TextPromptInputs.addRequest(builder, request3);
    TextPromptInputs.addPayload(builder, payload);
    return TextPromptInputs.endTextPromptInputs(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-trace-point.js
var TrackTracePoint = class _TrackTracePoint {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTrackTracePoint(bb, obj) {
    return (obj || new _TrackTracePoint()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTrackTracePoint(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TrackTracePoint()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  x() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  y() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : 0;
  }
  sample(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new TrackingSample()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startTrackTracePoint(builder) {
    builder.startObject(3);
  }
  static addX(builder, x) {
    builder.addFieldFloat32(0, x, 0);
  }
  static addY(builder, y) {
    builder.addFieldFloat32(1, y, 0);
  }
  static addSample(builder, sampleOffset) {
    builder.addFieldOffset(2, sampleOffset, 0);
  }
  static endTrackTracePoint(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new TrackTracePointT(this.x(), this.y(), this.sample() !== null ? this.sample().unpack() : null);
  }
  unpackTo(_o) {
    _o.x = this.x();
    _o.y = this.y();
    _o.sample = this.sample() !== null ? this.sample().unpack() : null;
  }
};
var TrackTracePointT = class {
  constructor(x = 0, y = 0, sample = null) {
    this.x = x;
    this.y = y;
    this.sample = sample;
  }
  pack(builder) {
    const sample = this.sample !== null ? this.sample.pack(builder) : 0;
    TrackTracePoint.startTrackTracePoint(builder);
    TrackTracePoint.addX(builder, this.x);
    TrackTracePoint.addY(builder, this.y);
    TrackTracePoint.addSample(builder, sample);
    return TrackTracePoint.endTrackTracePoint(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-trace.js
var TrackTrace = class _TrackTrace {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTrackTrace(bb, obj) {
    return (obj || new _TrackTrace()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTrackTrace(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TrackTrace()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  identity(obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new TrackIdentity()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  points(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new TrackTracePoint()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  pointsLength() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  space(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new ImageSpace()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startTrackTrace(builder) {
    builder.startObject(4);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addIdentity(builder, identityOffset) {
    builder.addFieldOffset(1, identityOffset, 0);
  }
  static addPoints(builder, pointsOffset) {
    builder.addFieldOffset(2, pointsOffset, 0);
  }
  static createPointsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startPointsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addSpace(builder, spaceOffset) {
    builder.addFieldOffset(3, spaceOffset, 0);
  }
  static endTrackTrace(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new TrackTraceT(this.object() !== null ? this.object().unpack() : null, this.identity() !== null ? this.identity().unpack() : null, this.bb.createObjList(this.points.bind(this), this.pointsLength()), this.space() !== null ? this.space().unpack() : null);
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.identity = this.identity() !== null ? this.identity().unpack() : null;
    _o.points = this.bb.createObjList(this.points.bind(this), this.pointsLength());
    _o.space = this.space() !== null ? this.space().unpack() : null;
  }
};
var TrackTraceT = class {
  constructor(object = null, identity = null, points = [], space = null) {
    this.object = object;
    this.identity = identity;
    this.points = points;
    this.space = space;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    const identity = this.identity !== null ? this.identity.pack(builder) : 0;
    const points = TrackTrace.createPointsVector(builder, builder.createObjectOffsetList(this.points));
    const space = this.space !== null ? this.space.pack(builder) : 0;
    TrackTrace.startTrackTrace(builder);
    TrackTrace.addObject(builder, object);
    TrackTrace.addIdentity(builder, identity);
    TrackTrace.addPoints(builder, points);
    TrackTrace.addSpace(builder, space);
    return TrackTrace.endTrackTrace(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/track-traces.js
var TrackTraces = class _TrackTraces {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTrackTraces(bb, obj) {
    return (obj || new _TrackTraces()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTrackTraces(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TrackTraces()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("TRCE");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  traces(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new TrackTrace()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  tracesLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startTrackTraces(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addTraces(builder, tracesOffset) {
    builder.addFieldOffset(3, tracesOffset, 0);
  }
  static createTracesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startTracesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endTrackTraces(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishTrackTracesBuffer(builder, offset) {
    builder.finish(offset, "TRCE");
  }
  static finishSizePrefixedTrackTracesBuffer(builder, offset) {
    builder.finish(offset, "TRCE", true);
  }
  unpack() {
    return new TrackTracesT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.traces.bind(this), this.tracesLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.traces = this.bb.createObjList(this.traces.bind(this), this.tracesLength());
  }
};
var TrackTracesT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, traces = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.traces = traces;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const traces = TrackTraces.createTracesVector(builder, builder.createObjectOffsetList(this.traces));
    TrackTraces.startTrackTraces(builder);
    TrackTraces.addSchemaMajor(builder, this.schemaMajor);
    TrackTraces.addSchemaMinor(builder, this.schemaMinor);
    TrackTraces.addLayer(builder, layer2);
    TrackTraces.addTraces(builder, traces);
    return TrackTraces.endTrackTraces(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/turn-detection.js
var TurnDetection = class _TurnDetection {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTurnDetection(bb, obj) {
    return (obj || new _TurnDetection()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTurnDetection(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TurnDetection()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  turnProbability() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  turnComplete() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : null;
  }
  windowStartSample() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowEndSample() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowStartTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  windowEndTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  discontinuity() {
    const offset = this.bb.__offset(this.bb_pos, 18);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : false;
  }
  static startTurnDetection(builder) {
    builder.startObject(8);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addTurnProbability(builder, turnProbability) {
    builder.addFieldFloat32(1, turnProbability, null);
  }
  static addTurnComplete(builder, turnComplete) {
    builder.addFieldInt8(2, +turnComplete, null);
  }
  static addWindowStartSample(builder, windowStartSample) {
    builder.addFieldInt64(3, windowStartSample, BigInt("0"));
  }
  static addWindowEndSample(builder, windowEndSample) {
    builder.addFieldInt64(4, windowEndSample, BigInt("0"));
  }
  static addWindowStartTsNs(builder, windowStartTsNs) {
    builder.addFieldInt64(5, windowStartTsNs, null);
  }
  static addWindowEndTsNs(builder, windowEndTsNs) {
    builder.addFieldInt64(6, windowEndTsNs, null);
  }
  static addDiscontinuity(builder, discontinuity) {
    builder.addFieldInt8(7, +discontinuity, 0);
  }
  static endTurnDetection(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createTurnDetection(builder, objectOffset, turnProbability, turnComplete, windowStartSample, windowEndSample, windowStartTsNs, windowEndTsNs, discontinuity) {
    _TurnDetection.startTurnDetection(builder);
    _TurnDetection.addObject(builder, objectOffset);
    if (turnProbability !== null)
      _TurnDetection.addTurnProbability(builder, turnProbability);
    if (turnComplete !== null)
      _TurnDetection.addTurnComplete(builder, turnComplete);
    _TurnDetection.addWindowStartSample(builder, windowStartSample);
    _TurnDetection.addWindowEndSample(builder, windowEndSample);
    if (windowStartTsNs !== null)
      _TurnDetection.addWindowStartTsNs(builder, windowStartTsNs);
    if (windowEndTsNs !== null)
      _TurnDetection.addWindowEndTsNs(builder, windowEndTsNs);
    _TurnDetection.addDiscontinuity(builder, discontinuity);
    return _TurnDetection.endTurnDetection(builder);
  }
  unpack() {
    return new TurnDetectionT(this.object() !== null ? this.object().unpack() : null, this.turnProbability(), this.turnComplete(), this.windowStartSample(), this.windowEndSample(), this.windowStartTsNs(), this.windowEndTsNs(), this.discontinuity());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.turnProbability = this.turnProbability();
    _o.turnComplete = this.turnComplete();
    _o.windowStartSample = this.windowStartSample();
    _o.windowEndSample = this.windowEndSample();
    _o.windowStartTsNs = this.windowStartTsNs();
    _o.windowEndTsNs = this.windowEndTsNs();
    _o.discontinuity = this.discontinuity();
  }
};
var TurnDetectionT = class {
  constructor(object = null, turnProbability = null, turnComplete = null, windowStartSample = BigInt("0"), windowEndSample = BigInt("0"), windowStartTsNs = null, windowEndTsNs = null, discontinuity = false) {
    this.object = object;
    this.turnProbability = turnProbability;
    this.turnComplete = turnComplete;
    this.windowStartSample = windowStartSample;
    this.windowEndSample = windowEndSample;
    this.windowStartTsNs = windowStartTsNs;
    this.windowEndTsNs = windowEndTsNs;
    this.discontinuity = discontinuity;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    return TurnDetection.createTurnDetection(builder, object, this.turnProbability, this.turnComplete, this.windowStartSample, this.windowEndSample, this.windowStartTsNs, this.windowEndTsNs, this.discontinuity);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/turn-detections.js
var TurnDetections = class _TurnDetections {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsTurnDetections(bb, obj) {
    return (obj || new _TurnDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsTurnDetections(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _TurnDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("TURN");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  detections(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new TurnDetection()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  detectionsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startTurnDetections(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addDetections(builder, detectionsOffset) {
    builder.addFieldOffset(3, detectionsOffset, 0);
  }
  static createDetectionsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startDetectionsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endTurnDetections(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishTurnDetectionsBuffer(builder, offset) {
    builder.finish(offset, "TURN");
  }
  static finishSizePrefixedTurnDetectionsBuffer(builder, offset) {
    builder.finish(offset, "TURN", true);
  }
  unpack() {
    return new TurnDetectionsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.detections.bind(this), this.detectionsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.detections = this.bb.createObjList(this.detections.bind(this), this.detectionsLength());
  }
};
var TurnDetectionsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, detections = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.detections = detections;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const detections = TurnDetections.createDetectionsVector(builder, builder.createObjectOffsetList(this.detections));
    TurnDetections.startTurnDetections(builder);
    TurnDetections.addSchemaMajor(builder, this.schemaMajor);
    TurnDetections.addSchemaMinor(builder, this.schemaMinor);
    TurnDetections.addLayer(builder, layer2);
    TurnDetections.addDetections(builder, detections);
    return TurnDetections.endTurnDetections(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-reference-encoding.js
var PromptReferenceEncoding;
(function(PromptReferenceEncoding2) {
  PromptReferenceEncoding2[PromptReferenceEncoding2["Unknown"] = 0] = "Unknown";
  PromptReferenceEncoding2[PromptReferenceEncoding2["RGB8"] = 1] = "RGB8";
})(PromptReferenceEncoding || (PromptReferenceEncoding = {}));

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/prompt-reference-image.js
var PromptReferenceImage = class _PromptReferenceImage {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsPromptReferenceImage(bb, obj) {
    return (obj || new _PromptReferenceImage()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsPromptReferenceImage(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _PromptReferenceImage()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  width() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  height() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  encoding() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint8(this.bb_pos + offset) : PromptReferenceEncoding.Unknown;
  }
  pixels(index) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint8(this.bb.__vector(this.bb_pos + offset) + index) : 0;
  }
  pixelsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  pixelsArray() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? new Uint8Array(this.bb.bytes().buffer, this.bb.bytes().byteOffset + this.bb.__vector(this.bb_pos + offset), this.bb.__vector_len(this.bb_pos + offset)) : null;
  }
  static startPromptReferenceImage(builder) {
    builder.startObject(4);
  }
  static addWidth(builder, width) {
    builder.addFieldInt32(0, width, 0);
  }
  static addHeight(builder, height) {
    builder.addFieldInt32(1, height, 0);
  }
  static addEncoding(builder, encoding) {
    builder.addFieldInt8(2, encoding, PromptReferenceEncoding.Unknown);
  }
  static addPixels(builder, pixelsOffset) {
    builder.addFieldOffset(3, pixelsOffset, 0);
  }
  static createPixelsVector(builder, data) {
    builder.startVector(1, data.length, 1);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addInt8(data[i]);
    }
    return builder.endVector();
  }
  static startPixelsVector(builder, numElems) {
    builder.startVector(1, numElems, 1);
  }
  static endPromptReferenceImage(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createPromptReferenceImage(builder, width, height, encoding, pixelsOffset) {
    _PromptReferenceImage.startPromptReferenceImage(builder);
    _PromptReferenceImage.addWidth(builder, width);
    _PromptReferenceImage.addHeight(builder, height);
    _PromptReferenceImage.addEncoding(builder, encoding);
    _PromptReferenceImage.addPixels(builder, pixelsOffset);
    return _PromptReferenceImage.endPromptReferenceImage(builder);
  }
  unpack() {
    return new PromptReferenceImageT(this.width(), this.height(), this.encoding(), this.bb.createScalarList(this.pixels.bind(this), this.pixelsLength()));
  }
  unpackTo(_o) {
    _o.width = this.width();
    _o.height = this.height();
    _o.encoding = this.encoding();
    _o.pixels = this.bb.createScalarList(this.pixels.bind(this), this.pixelsLength());
  }
};
var PromptReferenceImageT = class {
  constructor(width = 0, height = 0, encoding = PromptReferenceEncoding.Unknown, pixels = []) {
    this.width = width;
    this.height = height;
    this.encoding = encoding;
    this.pixels = pixels;
  }
  pack(builder) {
    const pixels = PromptReferenceImage.createPixelsVector(builder, this.pixels);
    return PromptReferenceImage.createPromptReferenceImage(builder, this.width, this.height, this.encoding, pixels);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-box.js
var VisualPromptBox = class _VisualPromptBox {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVisualPromptBox(bb, obj) {
    return (obj || new _VisualPromptBox()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVisualPromptBox(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VisualPromptBox()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  left() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  top() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  right() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  bottom() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readFloat64(this.bb_pos + offset) : 0;
  }
  static startVisualPromptBox(builder) {
    builder.startObject(4);
  }
  static addLeft(builder, left) {
    builder.addFieldFloat64(0, left, 0);
  }
  static addTop(builder, top) {
    builder.addFieldFloat64(1, top, 0);
  }
  static addRight(builder, right) {
    builder.addFieldFloat64(2, right, 0);
  }
  static addBottom(builder, bottom) {
    builder.addFieldFloat64(3, bottom, 0);
  }
  static endVisualPromptBox(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createVisualPromptBox(builder, left, top, right, bottom) {
    _VisualPromptBox.startVisualPromptBox(builder);
    _VisualPromptBox.addLeft(builder, left);
    _VisualPromptBox.addTop(builder, top);
    _VisualPromptBox.addRight(builder, right);
    _VisualPromptBox.addBottom(builder, bottom);
    return _VisualPromptBox.endVisualPromptBox(builder);
  }
  unpack() {
    return new VisualPromptBoxT(this.left(), this.top(), this.right(), this.bottom());
  }
  unpackTo(_o) {
    _o.left = this.left();
    _o.top = this.top();
    _o.right = this.right();
    _o.bottom = this.bottom();
  }
};
var VisualPromptBoxT = class {
  constructor(left = 0, top = 0, right = 0, bottom = 0) {
    this.left = left;
    this.top = top;
    this.right = right;
    this.bottom = bottom;
  }
  pack(builder) {
    return VisualPromptBox.createVisualPromptBox(builder, this.left, this.top, this.right, this.bottom);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-group.js
var VisualPromptGroup = class _VisualPromptGroup {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVisualPromptGroup(bb, obj) {
    return (obj || new _VisualPromptGroup()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVisualPromptGroup(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VisualPromptGroup()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  groupId(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  displayName(optionalEncoding) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__string(this.bb_pos + offset, optionalEncoding) : null;
  }
  referenceIndex() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? this.bb.readUint32(this.bb_pos + offset) : 0;
  }
  box(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new VisualPromptBox()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startVisualPromptGroup(builder) {
    builder.startObject(4);
  }
  static addGroupId(builder, groupIdOffset) {
    builder.addFieldOffset(0, groupIdOffset, 0);
  }
  static addDisplayName(builder, displayNameOffset) {
    builder.addFieldOffset(1, displayNameOffset, 0);
  }
  static addReferenceIndex(builder, referenceIndex) {
    builder.addFieldInt32(2, referenceIndex, 0);
  }
  static addBox(builder, boxOffset) {
    builder.addFieldOffset(3, boxOffset, 0);
  }
  static endVisualPromptGroup(builder) {
    const offset = builder.endObject();
    return offset;
  }
  unpack() {
    return new VisualPromptGroupT(this.groupId(), this.displayName(), this.referenceIndex(), this.box() !== null ? this.box().unpack() : null);
  }
  unpackTo(_o) {
    _o.groupId = this.groupId();
    _o.displayName = this.displayName();
    _o.referenceIndex = this.referenceIndex();
    _o.box = this.box() !== null ? this.box().unpack() : null;
  }
};
var VisualPromptGroupT = class {
  constructor(groupId = null, displayName = null, referenceIndex = 0, box = null) {
    this.groupId = groupId;
    this.displayName = displayName;
    this.referenceIndex = referenceIndex;
    this.box = box;
  }
  pack(builder) {
    const groupId = this.groupId !== null ? builder.createString(this.groupId) : 0;
    const displayName = this.displayName !== null ? builder.createString(this.displayName) : 0;
    const box = this.box !== null ? this.box.pack(builder) : 0;
    VisualPromptGroup.startVisualPromptGroup(builder);
    VisualPromptGroup.addGroupId(builder, groupId);
    VisualPromptGroup.addDisplayName(builder, displayName);
    VisualPromptGroup.addReferenceIndex(builder, this.referenceIndex);
    VisualPromptGroup.addBox(builder, box);
    return VisualPromptGroup.endVisualPromptGroup(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-payload.js
var VisualPromptPayload = class _VisualPromptPayload {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVisualPromptPayload(bb, obj) {
    return (obj || new _VisualPromptPayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVisualPromptPayload(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VisualPromptPayload()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  references(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new PromptReferenceImage()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  referencesLength() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  groups(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? (obj || new VisualPromptGroup()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  groupsLength() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startVisualPromptPayload(builder) {
    builder.startObject(2);
  }
  static addReferences(builder, referencesOffset) {
    builder.addFieldOffset(0, referencesOffset, 0);
  }
  static createReferencesVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startReferencesVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static addGroups(builder, groupsOffset) {
    builder.addFieldOffset(1, groupsOffset, 0);
  }
  static createGroupsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startGroupsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endVisualPromptPayload(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createVisualPromptPayload(builder, referencesOffset, groupsOffset) {
    _VisualPromptPayload.startVisualPromptPayload(builder);
    _VisualPromptPayload.addReferences(builder, referencesOffset);
    _VisualPromptPayload.addGroups(builder, groupsOffset);
    return _VisualPromptPayload.endVisualPromptPayload(builder);
  }
  unpack() {
    return new VisualPromptPayloadT(this.bb.createObjList(this.references.bind(this), this.referencesLength()), this.bb.createObjList(this.groups.bind(this), this.groupsLength()));
  }
  unpackTo(_o) {
    _o.references = this.bb.createObjList(this.references.bind(this), this.referencesLength());
    _o.groups = this.bb.createObjList(this.groups.bind(this), this.groupsLength());
  }
};
var VisualPromptPayloadT = class {
  constructor(references = [], groups = []) {
    this.references = references;
    this.groups = groups;
  }
  pack(builder) {
    const references = VisualPromptPayload.createReferencesVector(builder, builder.createObjectOffsetList(this.references));
    const groups = VisualPromptPayload.createGroupsVector(builder, builder.createObjectOffsetList(this.groups));
    return VisualPromptPayload.createVisualPromptPayload(builder, references, groups);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/visual-prompt-inputs.js
var VisualPromptInputs = class _VisualPromptInputs {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVisualPromptInputs(bb, obj) {
    return (obj || new _VisualPromptInputs()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVisualPromptInputs(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VisualPromptInputs()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("VPRM");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  request(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new RequestEnvelope()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  payload(obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new VisualPromptPayload()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  static startVisualPromptInputs(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addRequest(builder, requestOffset) {
    builder.addFieldOffset(2, requestOffset, 0);
  }
  static addPayload(builder, payloadOffset) {
    builder.addFieldOffset(3, payloadOffset, 0);
  }
  static endVisualPromptInputs(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishVisualPromptInputsBuffer(builder, offset) {
    builder.finish(offset, "VPRM");
  }
  static finishSizePrefixedVisualPromptInputsBuffer(builder, offset) {
    builder.finish(offset, "VPRM", true);
  }
  unpack() {
    return new VisualPromptInputsT(this.schemaMajor(), this.schemaMinor(), this.request() !== null ? this.request().unpack() : null, this.payload() !== null ? this.payload().unpack() : null);
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.request = this.request() !== null ? this.request().unpack() : null;
    _o.payload = this.payload() !== null ? this.payload().unpack() : null;
  }
};
var VisualPromptInputsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, request3 = null, payload = null) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.request = request3;
    this.payload = payload;
  }
  pack(builder) {
    const request3 = this.request !== null ? this.request.pack(builder) : 0;
    const payload = this.payload !== null ? this.payload.pack(builder) : 0;
    VisualPromptInputs.startVisualPromptInputs(builder);
    VisualPromptInputs.addSchemaMajor(builder, this.schemaMajor);
    VisualPromptInputs.addSchemaMinor(builder, this.schemaMinor);
    VisualPromptInputs.addRequest(builder, request3);
    VisualPromptInputs.addPayload(builder, payload);
    return VisualPromptInputs.endVisualPromptInputs(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/voice-activity-detection.js
var VoiceActivityDetection = class _VoiceActivityDetection {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVoiceActivityDetection(bb, obj) {
    return (obj || new _VoiceActivityDetection()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVoiceActivityDetection(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VoiceActivityDetection()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  object(obj) {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? (obj || new ObjectMeta()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  speechProbability() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readFloat32(this.bb_pos + offset) : null;
  }
  speechActive() {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : null;
  }
  windowStartSample() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowEndSample() {
    const offset = this.bb.__offset(this.bb_pos, 12);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : BigInt("0");
  }
  windowStartTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 14);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  windowEndTsNs() {
    const offset = this.bb.__offset(this.bb_pos, 16);
    return offset ? this.bb.readUint64(this.bb_pos + offset) : null;
  }
  discontinuity() {
    const offset = this.bb.__offset(this.bb_pos, 18);
    return offset ? !!this.bb.readInt8(this.bb_pos + offset) : false;
  }
  static startVoiceActivityDetection(builder) {
    builder.startObject(8);
  }
  static addObject(builder, objectOffset) {
    builder.addFieldOffset(0, objectOffset, 0);
  }
  static addSpeechProbability(builder, speechProbability) {
    builder.addFieldFloat32(1, speechProbability, null);
  }
  static addSpeechActive(builder, speechActive) {
    builder.addFieldInt8(2, +speechActive, null);
  }
  static addWindowStartSample(builder, windowStartSample) {
    builder.addFieldInt64(3, windowStartSample, BigInt("0"));
  }
  static addWindowEndSample(builder, windowEndSample) {
    builder.addFieldInt64(4, windowEndSample, BigInt("0"));
  }
  static addWindowStartTsNs(builder, windowStartTsNs) {
    builder.addFieldInt64(5, windowStartTsNs, null);
  }
  static addWindowEndTsNs(builder, windowEndTsNs) {
    builder.addFieldInt64(6, windowEndTsNs, null);
  }
  static addDiscontinuity(builder, discontinuity) {
    builder.addFieldInt8(7, +discontinuity, 0);
  }
  static endVoiceActivityDetection(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static createVoiceActivityDetection(builder, objectOffset, speechProbability, speechActive, windowStartSample, windowEndSample, windowStartTsNs, windowEndTsNs, discontinuity) {
    _VoiceActivityDetection.startVoiceActivityDetection(builder);
    _VoiceActivityDetection.addObject(builder, objectOffset);
    if (speechProbability !== null)
      _VoiceActivityDetection.addSpeechProbability(builder, speechProbability);
    if (speechActive !== null)
      _VoiceActivityDetection.addSpeechActive(builder, speechActive);
    _VoiceActivityDetection.addWindowStartSample(builder, windowStartSample);
    _VoiceActivityDetection.addWindowEndSample(builder, windowEndSample);
    if (windowStartTsNs !== null)
      _VoiceActivityDetection.addWindowStartTsNs(builder, windowStartTsNs);
    if (windowEndTsNs !== null)
      _VoiceActivityDetection.addWindowEndTsNs(builder, windowEndTsNs);
    _VoiceActivityDetection.addDiscontinuity(builder, discontinuity);
    return _VoiceActivityDetection.endVoiceActivityDetection(builder);
  }
  unpack() {
    return new VoiceActivityDetectionT(this.object() !== null ? this.object().unpack() : null, this.speechProbability(), this.speechActive(), this.windowStartSample(), this.windowEndSample(), this.windowStartTsNs(), this.windowEndTsNs(), this.discontinuity());
  }
  unpackTo(_o) {
    _o.object = this.object() !== null ? this.object().unpack() : null;
    _o.speechProbability = this.speechProbability();
    _o.speechActive = this.speechActive();
    _o.windowStartSample = this.windowStartSample();
    _o.windowEndSample = this.windowEndSample();
    _o.windowStartTsNs = this.windowStartTsNs();
    _o.windowEndTsNs = this.windowEndTsNs();
    _o.discontinuity = this.discontinuity();
  }
};
var VoiceActivityDetectionT = class {
  constructor(object = null, speechProbability = null, speechActive = null, windowStartSample = BigInt("0"), windowEndSample = BigInt("0"), windowStartTsNs = null, windowEndTsNs = null, discontinuity = false) {
    this.object = object;
    this.speechProbability = speechProbability;
    this.speechActive = speechActive;
    this.windowStartSample = windowStartSample;
    this.windowEndSample = windowEndSample;
    this.windowStartTsNs = windowStartTsNs;
    this.windowEndTsNs = windowEndTsNs;
    this.discontinuity = discontinuity;
  }
  pack(builder) {
    const object = this.object !== null ? this.object.pack(builder) : 0;
    return VoiceActivityDetection.createVoiceActivityDetection(builder, object, this.speechProbability, this.speechActive, this.windowStartSample, this.windowEndSample, this.windowStartTsNs, this.windowEndTsNs, this.discontinuity);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/fb/open-perception-kit/metadata/voice-activity-detections.js
var VoiceActivityDetections = class _VoiceActivityDetections {
  constructor() {
    this.bb = null;
    this.bb_pos = 0;
  }
  __init(i, bb) {
    this.bb_pos = i;
    this.bb = bb;
    return this;
  }
  static getRootAsVoiceActivityDetections(bb, obj) {
    return (obj || new _VoiceActivityDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static getSizePrefixedRootAsVoiceActivityDetections(bb, obj) {
    bb.setPosition(bb.position() + SIZE_PREFIX_LENGTH);
    return (obj || new _VoiceActivityDetections()).__init(bb.readInt32(bb.position()) + bb.position(), bb);
  }
  static bufferHasIdentifier(bb) {
    return bb.__has_identifier("VACT");
  }
  schemaMajor() {
    const offset = this.bb.__offset(this.bb_pos, 4);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 1;
  }
  schemaMinor() {
    const offset = this.bb.__offset(this.bb_pos, 6);
    return offset ? this.bb.readUint16(this.bb_pos + offset) : 0;
  }
  layer(obj) {
    const offset = this.bb.__offset(this.bb_pos, 8);
    return offset ? (obj || new LayerInfo()).__init(this.bb.__indirect(this.bb_pos + offset), this.bb) : null;
  }
  detections(index, obj) {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? (obj || new VoiceActivityDetection()).__init(this.bb.__indirect(this.bb.__vector(this.bb_pos + offset) + index * 4), this.bb) : null;
  }
  detectionsLength() {
    const offset = this.bb.__offset(this.bb_pos, 10);
    return offset ? this.bb.__vector_len(this.bb_pos + offset) : 0;
  }
  static startVoiceActivityDetections(builder) {
    builder.startObject(4);
  }
  static addSchemaMajor(builder, schemaMajor) {
    builder.addFieldInt16(0, schemaMajor, 1);
  }
  static addSchemaMinor(builder, schemaMinor) {
    builder.addFieldInt16(1, schemaMinor, 0);
  }
  static addLayer(builder, layerOffset) {
    builder.addFieldOffset(2, layerOffset, 0);
  }
  static addDetections(builder, detectionsOffset) {
    builder.addFieldOffset(3, detectionsOffset, 0);
  }
  static createDetectionsVector(builder, data) {
    builder.startVector(4, data.length, 4);
    for (let i = data.length - 1; i >= 0; i--) {
      builder.addOffset(data[i]);
    }
    return builder.endVector();
  }
  static startDetectionsVector(builder, numElems) {
    builder.startVector(4, numElems, 4);
  }
  static endVoiceActivityDetections(builder) {
    const offset = builder.endObject();
    return offset;
  }
  static finishVoiceActivityDetectionsBuffer(builder, offset) {
    builder.finish(offset, "VACT");
  }
  static finishSizePrefixedVoiceActivityDetectionsBuffer(builder, offset) {
    builder.finish(offset, "VACT", true);
  }
  unpack() {
    return new VoiceActivityDetectionsT(this.schemaMajor(), this.schemaMinor(), this.layer() !== null ? this.layer().unpack() : null, this.bb.createObjList(this.detections.bind(this), this.detectionsLength()));
  }
  unpackTo(_o) {
    _o.schemaMajor = this.schemaMajor();
    _o.schemaMinor = this.schemaMinor();
    _o.layer = this.layer() !== null ? this.layer().unpack() : null;
    _o.detections = this.bb.createObjList(this.detections.bind(this), this.detectionsLength());
  }
};
var VoiceActivityDetectionsT = class {
  constructor(schemaMajor = 1, schemaMinor = 0, layer2 = null, detections = []) {
    this.schemaMajor = schemaMajor;
    this.schemaMinor = schemaMinor;
    this.layer = layer2;
    this.detections = detections;
  }
  pack(builder) {
    const layer2 = this.layer !== null ? this.layer.pack(builder) : 0;
    const detections = VoiceActivityDetections.createDetectionsVector(builder, builder.createObjectOffsetList(this.detections));
    VoiceActivityDetections.startVoiceActivityDetections(builder);
    VoiceActivityDetections.addSchemaMajor(builder, this.schemaMajor);
    VoiceActivityDetections.addSchemaMinor(builder, this.schemaMinor);
    VoiceActivityDetections.addLayer(builder, layer2);
    VoiceActivityDetections.addDetections(builder, detections);
    return VoiceActivityDetections.endVoiceActivityDetections(builder);
  }
};

// generated/open_perception_kit/ts/dist/open_perception_kit/registry.js
var decode_7964581217120819572 = (blob) => AudioWindows.getRootAsAudioWindows(new ByteBuffer(blob)).unpack();
var verify_7964581217120819572 = (blob) => AudioWindows.bufferHasIdentifier(new ByteBuffer(blob));
var decode_3248104387212218840 = (blob) => BoxDetections.getRootAsBoxDetections(new ByteBuffer(blob)).unpack();
var verify_3248104387212218840 = (blob) => BoxDetections.bufferHasIdentifier(new ByteBuffer(blob));
var decode_2013649934701805985 = (blob) => BoxPromptInputs.getRootAsBoxPromptInputs(new ByteBuffer(blob)).unpack();
var verify_2013649934701805985 = (blob) => BoxPromptInputs.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7630654510173219138 = (blob) => CameraContacts.getRootAsCameraContacts(new ByteBuffer(blob)).unpack();
var verify_7630654510173219138 = (blob) => CameraContacts.bufferHasIdentifier(new ByteBuffer(blob));
var decode_3375056508603945320 = (blob) => Classifications.getRootAsClassifications(new ByteBuffer(blob)).unpack();
var verify_3375056508603945320 = (blob) => Classifications.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7405118185953829734 = (blob) => FilteredDetections.getRootAsFilteredDetections(new ByteBuffer(blob)).unpack();
var verify_7405118185953829734 = (blob) => FilteredDetections.bufferHasIdentifier(new ByteBuffer(blob));
var decode_5246681475592864076 = (blob) => FrameContext.getRootAsFrameContext(new ByteBuffer(blob)).unpack();
var verify_5246681475592864076 = (blob) => FrameContext.bufferHasIdentifier(new ByteBuffer(blob));
var decode_2074688595509212520 = (blob) => FrameIdentity.getRootAsFrameIdentity(new ByteBuffer(blob)).unpack();
var verify_2074688595509212520 = (blob) => FrameIdentity.bufferHasIdentifier(new ByteBuffer(blob));
var decode_2646100978796938776 = (blob) => GazeMeasurements.getRootAsGazeMeasurements(new ByteBuffer(blob)).unpack();
var verify_2646100978796938776 = (blob) => GazeMeasurements.bufferHasIdentifier(new ByteBuffer(blob));
var decode_6128765272610794795 = (blob) => InferenceRegion.getRootAsInferenceRegion(new ByteBuffer(blob)).unpack();
var verify_6128765272610794795 = (blob) => InferenceRegion.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7634499802271603959 = (blob) => InstanceSegmentationMasks.getRootAsInstanceSegmentationMasks(new ByteBuffer(blob)).unpack();
var verify_7634499802271603959 = (blob) => InstanceSegmentationMasks.bufferHasIdentifier(new ByteBuffer(blob));
var decode_6121378805478677067 = (blob) => ObjectEmbeddings.getRootAsObjectEmbeddings(new ByteBuffer(blob)).unpack();
var verify_6121378805478677067 = (blob) => ObjectEmbeddings.bufferHasIdentifier(new ByteBuffer(blob));
var decode_5316059591418463553 = (blob) => ObjectTracks.getRootAsObjectTracks(new ByteBuffer(blob)).unpack();
var verify_5316059591418463553 = (blob) => ObjectTracks.bufferHasIdentifier(new ByteBuffer(blob));
var decode_2630163151625760217 = (blob) => PerformanceMeasurements.getRootAsPerformanceMeasurements(new ByteBuffer(blob)).unpack();
var verify_2630163151625760217 = (blob) => PerformanceMeasurements.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7550522492754457054 = (blob) => PersonPresences.getRootAsPersonPresences(new ByteBuffer(blob)).unpack();
var verify_7550522492754457054 = (blob) => PersonPresences.bufferHasIdentifier(new ByteBuffer(blob));
var decode_4206868447697726802 = (blob) => PitchEstimates.getRootAsPitchEstimates(new ByteBuffer(blob)).unpack();
var verify_4206868447697726802 = (blob) => PitchEstimates.bufferHasIdentifier(new ByteBuffer(blob));
var decode_5708111647489290303 = (blob) => PromptAssociation.getRootAsPromptAssociation(new ByteBuffer(blob)).unpack();
var verify_5708111647489290303 = (blob) => PromptAssociation.bufferHasIdentifier(new ByteBuffer(blob));
var decode_6856665566271924322 = (blob) => ScopedPersonPresences.getRootAsScopedPersonPresences(new ByteBuffer(blob)).unpack();
var verify_6856665566271924322 = (blob) => ScopedPersonPresences.bufferHasIdentifier(new ByteBuffer(blob));
var decode_3128408959875976772 = (blob) => SegmentationMasks.getRootAsSegmentationMasks(new ByteBuffer(blob)).unpack();
var verify_3128408959875976772 = (blob) => SegmentationMasks.bufferHasIdentifier(new ByteBuffer(blob));
var decode_133049182594848948 = (blob) => SemanticSegmentationMasks.getRootAsSemanticSegmentationMasks(new ByteBuffer(blob)).unpack();
var verify_133049182594848948 = (blob) => SemanticSegmentationMasks.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7676226797863811345 = (blob) => TextPromptInputs.getRootAsTextPromptInputs(new ByteBuffer(blob)).unpack();
var verify_7676226797863811345 = (blob) => TextPromptInputs.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7618457940451616939 = (blob) => TrackTraces.getRootAsTrackTraces(new ByteBuffer(blob)).unpack();
var verify_7618457940451616939 = (blob) => TrackTraces.bufferHasIdentifier(new ByteBuffer(blob));
var decode_7194963704333257544 = (blob) => TurnDetections.getRootAsTurnDetections(new ByteBuffer(blob)).unpack();
var verify_7194963704333257544 = (blob) => TurnDetections.bufferHasIdentifier(new ByteBuffer(blob));
var decode_1751078931098357144 = (blob) => VisualPromptInputs.getRootAsVisualPromptInputs(new ByteBuffer(blob)).unpack();
var verify_1751078931098357144 = (blob) => VisualPromptInputs.bufferHasIdentifier(new ByteBuffer(blob));
var decode_4750671262425495264 = (blob) => VoiceActivityDetections.getRootAsVoiceActivityDetections(new ByteBuffer(blob)).unpack();
var verify_4750671262425495264 = (blob) => VoiceActivityDetections.bufferHasIdentifier(new ByteBuffer(blob));
var _TYPE_REGISTRY = /* @__PURE__ */ new Map([
  [7964581217120819572n, {
    name: "open_perception_kit::metadata::AudioWindows",
    root_type: "AudioWindows",
    qualified_root_type: "open_perception_kit.metadata.AudioWindows",
    file_identifier: "AWIN",
    decode: decode_7964581217120819572,
    verify: verify_7964581217120819572
  }],
  [3248104387212218840n, {
    name: "open_perception_kit::metadata::BoxDetections",
    root_type: "BoxDetections",
    qualified_root_type: "open_perception_kit.metadata.BoxDetections",
    file_identifier: "BDET",
    decode: decode_3248104387212218840,
    verify: verify_3248104387212218840
  }],
  [2013649934701805985n, {
    name: "open_perception_kit::metadata::BoxPromptInputs",
    root_type: "BoxPromptInputs",
    qualified_root_type: "open_perception_kit.metadata.BoxPromptInputs",
    file_identifier: "BPRM",
    decode: decode_2013649934701805985,
    verify: verify_2013649934701805985
  }],
  [7630654510173219138n, {
    name: "open_perception_kit::metadata::CameraContacts",
    root_type: "CameraContacts",
    qualified_root_type: "open_perception_kit.metadata.CameraContacts",
    file_identifier: "CCON",
    decode: decode_7630654510173219138,
    verify: verify_7630654510173219138
  }],
  [3375056508603945320n, {
    name: "open_perception_kit::metadata::Classifications",
    root_type: "Classifications",
    qualified_root_type: "open_perception_kit.metadata.Classifications",
    file_identifier: "CLSF",
    decode: decode_3375056508603945320,
    verify: verify_3375056508603945320
  }],
  [7405118185953829734n, {
    name: "open_perception_kit::metadata::FilteredDetections",
    root_type: "FilteredDetections",
    qualified_root_type: "open_perception_kit.metadata.FilteredDetections",
    file_identifier: "FDET",
    decode: decode_7405118185953829734,
    verify: verify_7405118185953829734
  }],
  [5246681475592864076n, {
    name: "open_perception_kit::metadata::FrameContext",
    root_type: "FrameContext",
    qualified_root_type: "open_perception_kit.metadata.FrameContext",
    file_identifier: "FCTX",
    decode: decode_5246681475592864076,
    verify: verify_5246681475592864076
  }],
  [2074688595509212520n, {
    name: "open_perception_kit::metadata::FrameIdentity",
    root_type: "FrameIdentity",
    qualified_root_type: "open_perception_kit.metadata.FrameIdentity",
    file_identifier: "FRID",
    decode: decode_2074688595509212520,
    verify: verify_2074688595509212520
  }],
  [2646100978796938776n, {
    name: "open_perception_kit::metadata::GazeMeasurements",
    root_type: "GazeMeasurements",
    qualified_root_type: "open_perception_kit.metadata.GazeMeasurements",
    file_identifier: "GZMS",
    decode: decode_2646100978796938776,
    verify: verify_2646100978796938776
  }],
  [6128765272610794795n, {
    name: "open_perception_kit::metadata::InferenceRegion",
    root_type: "InferenceRegion",
    qualified_root_type: "open_perception_kit.metadata.InferenceRegion",
    file_identifier: "IREG",
    decode: decode_6128765272610794795,
    verify: verify_6128765272610794795
  }],
  [7634499802271603959n, {
    name: "open_perception_kit::metadata::InstanceSegmentationMasks",
    root_type: "InstanceSegmentationMasks",
    qualified_root_type: "open_perception_kit.metadata.InstanceSegmentationMasks",
    file_identifier: "ISGM",
    decode: decode_7634499802271603959,
    verify: verify_7634499802271603959
  }],
  [6121378805478677067n, {
    name: "open_perception_kit::metadata::ObjectEmbeddings",
    root_type: "ObjectEmbeddings",
    qualified_root_type: "open_perception_kit.metadata.ObjectEmbeddings",
    file_identifier: "EMBE",
    decode: decode_6121378805478677067,
    verify: verify_6121378805478677067
  }],
  [5316059591418463553n, {
    name: "open_perception_kit::metadata::ObjectTracks",
    root_type: "ObjectTracks",
    qualified_root_type: "open_perception_kit.metadata.ObjectTracks",
    file_identifier: "TRKS",
    decode: decode_5316059591418463553,
    verify: verify_5316059591418463553
  }],
  [2630163151625760217n, {
    name: "open_perception_kit::metadata::PerformanceMeasurements",
    root_type: "PerformanceMeasurements",
    qualified_root_type: "open_perception_kit.metadata.PerformanceMeasurements",
    file_identifier: "PMET",
    decode: decode_2630163151625760217,
    verify: verify_2630163151625760217
  }],
  [7550522492754457054n, {
    name: "open_perception_kit::metadata::PersonPresences",
    root_type: "PersonPresences",
    qualified_root_type: "open_perception_kit.metadata.PersonPresences",
    file_identifier: "PPRS",
    decode: decode_7550522492754457054,
    verify: verify_7550522492754457054
  }],
  [4206868447697726802n, {
    name: "open_perception_kit::metadata::PitchEstimates",
    root_type: "PitchEstimates",
    qualified_root_type: "open_perception_kit.metadata.PitchEstimates",
    file_identifier: "PTCH",
    decode: decode_4206868447697726802,
    verify: verify_4206868447697726802
  }],
  [5708111647489290303n, {
    name: "open_perception_kit::metadata::PromptAssociation",
    root_type: "PromptAssociation",
    qualified_root_type: "open_perception_kit.metadata.PromptAssociation",
    file_identifier: "PRAS",
    decode: decode_5708111647489290303,
    verify: verify_5708111647489290303
  }],
  [6856665566271924322n, {
    name: "open_perception_kit::metadata::ScopedPersonPresences",
    root_type: "ScopedPersonPresences",
    qualified_root_type: "open_perception_kit.metadata.ScopedPersonPresences",
    file_identifier: "SPRS",
    decode: decode_6856665566271924322,
    verify: verify_6856665566271924322
  }],
  [3128408959875976772n, {
    name: "open_perception_kit::metadata::SegmentationMasks",
    root_type: "SegmentationMasks",
    qualified_root_type: "open_perception_kit.metadata.SegmentationMasks",
    file_identifier: "SGMS",
    decode: decode_3128408959875976772,
    verify: verify_3128408959875976772
  }],
  [133049182594848948n, {
    name: "open_perception_kit::metadata::SemanticSegmentationMasks",
    root_type: "SemanticSegmentationMasks",
    qualified_root_type: "open_perception_kit.metadata.SemanticSegmentationMasks",
    file_identifier: "SSGM",
    decode: decode_133049182594848948,
    verify: verify_133049182594848948
  }],
  [7676226797863811345n, {
    name: "open_perception_kit::metadata::TextPromptInputs",
    root_type: "TextPromptInputs",
    qualified_root_type: "open_perception_kit.metadata.TextPromptInputs",
    file_identifier: "TPRM",
    decode: decode_7676226797863811345,
    verify: verify_7676226797863811345
  }],
  [7618457940451616939n, {
    name: "open_perception_kit::metadata::TrackTraces",
    root_type: "TrackTraces",
    qualified_root_type: "open_perception_kit.metadata.TrackTraces",
    file_identifier: "TRCE",
    decode: decode_7618457940451616939,
    verify: verify_7618457940451616939
  }],
  [7194963704333257544n, {
    name: "open_perception_kit::metadata::TurnDetections",
    root_type: "TurnDetections",
    qualified_root_type: "open_perception_kit.metadata.TurnDetections",
    file_identifier: "TURN",
    decode: decode_7194963704333257544,
    verify: verify_7194963704333257544
  }],
  [1751078931098357144n, {
    name: "open_perception_kit::metadata::VisualPromptInputs",
    root_type: "VisualPromptInputs",
    qualified_root_type: "open_perception_kit.metadata.VisualPromptInputs",
    file_identifier: "VPRM",
    decode: decode_1751078931098357144,
    verify: verify_1751078931098357144
  }],
  [4750671262425495264n, {
    name: "open_perception_kit::metadata::VoiceActivityDetections",
    root_type: "VoiceActivityDetections",
    qualified_root_type: "open_perception_kit.metadata.VoiceActivityDetections",
    file_identifier: "VACT",
    decode: decode_4750671262425495264,
    verify: verify_4750671262425495264
  }]
]);
var _CLASS_TO_ID = /* @__PURE__ */ new Map([
  [AudioWindowsT, 7964581217120819572n],
  [BoxDetectionsT, 3248104387212218840n],
  [BoxPromptInputsT, 2013649934701805985n],
  [CameraContactsT, 7630654510173219138n],
  [ClassificationsT, 3375056508603945320n],
  [FilteredDetectionsT, 7405118185953829734n],
  [FrameContextT, 5246681475592864076n],
  [FrameIdentityT, 2074688595509212520n],
  [GazeMeasurementsT, 2646100978796938776n],
  [InferenceRegionT, 6128765272610794795n],
  [InstanceSegmentationMasksT, 7634499802271603959n],
  [ObjectEmbeddingsT, 6121378805478677067n],
  [ObjectTracksT, 5316059591418463553n],
  [PerformanceMeasurementsT, 2630163151625760217n],
  [PersonPresencesT, 7550522492754457054n],
  [PitchEstimatesT, 4206868447697726802n],
  [PromptAssociationT, 5708111647489290303n],
  [ScopedPersonPresencesT, 6856665566271924322n],
  [SegmentationMasksT, 3128408959875976772n],
  [SemanticSegmentationMasksT, 133049182594848948n],
  [TextPromptInputsT, 7676226797863811345n],
  [TrackTracesT, 7618457940451616939n],
  [TurnDetectionsT, 7194963704333257544n],
  [VisualPromptInputsT, 1751078931098357144n],
  [VoiceActivityDetectionsT, 4750671262425495264n]
]);

// generated/open_perception_kit/ts/dist/open_perception_kit/envelope.js
var __classPrivateFieldSet = function(receiver, state2, value, kind, f) {
  if (kind === "m") throw new TypeError("Private method is not writable");
  if (kind === "a" && !f) throw new TypeError("Private accessor was defined without a setter");
  if (typeof state2 === "function" ? receiver !== state2 || !f : !state2.has(receiver)) throw new TypeError("Cannot write private member to an object whose class did not declare it");
  return kind === "a" ? f.call(receiver, value) : f ? f.value = value : state2.set(receiver, value), value;
};
var __classPrivateFieldGet = function(receiver, state2, kind, f) {
  if (kind === "a" && !f) throw new TypeError("Private accessor was defined without a getter");
  if (typeof state2 === "function" ? receiver !== state2 || !f : !state2.has(receiver)) throw new TypeError("Cannot read private member from an object whose class did not declare it");
  return kind === "m" ? f : kind === "a" ? f.call(receiver) : f ? f.value : state2.get(receiver);
};
var _ExternalKey_value;
var SDK_NAME = "open_perception_kit";
var SDK_VERSION = "1.7.0";
var SCHEMA_SET_SHA256 = "a72b76feeedf18347bb6b4602045b66fab9e425f897ed08a0da0e4f35a5bfe9e";
var EXTERNAL_KEY_MIN = BigInt("9223372036854775808");
var EXTERNAL_KEY_MASK = EXTERNAL_KEY_MIN - BigInt(1);
var EXTERNAL_HASH_OFFSET = BigInt("14695981039346656037");
var EXTERNAL_HASH_PRIME = BigInt("1099511628211");
var UINT64_MASK = BigInt("0xffffffffffffffff");
var textEncoder = new TextEncoder();
var externalKeyToken = /* @__PURE__ */ Symbol("external-key");
var SEMANTIC_VERSION_PATTERN = /^(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)$/;
var ProducerIdentityStatus;
(function(ProducerIdentityStatus2) {
  ProducerIdentityStatus2["NameMismatch"] = "name_mismatch";
  ProducerIdentityStatus2["ExactMatch"] = "exact_match";
  ProducerIdentityStatus2["CompatibleMatch"] = "compatible_match";
  ProducerIdentityStatus2["VersionMismatch"] = "version_mismatch";
})(ProducerIdentityStatus || (ProducerIdentityStatus = {}));
function isExternalKeyValue(value) {
  return value >= EXTERNAL_KEY_MIN && value <= UINT64_MASK;
}
var ExternalKey = class _ExternalKey {
  constructor(value, token) {
    _ExternalKey_value.set(this, void 0);
    if (token !== externalKeyToken || !isExternalKeyValue(value)) {
      throw new Error(`${SDK_NAME} external keys must be created with external_key()`);
    }
    __classPrivateFieldSet(this, _ExternalKey_value, value, "f");
  }
  static fromString(key) {
    if (typeof key !== "string") {
      throw new Error(`${SDK_NAME} external key must be a string`);
    }
    let value = EXTERNAL_HASH_OFFSET;
    for (const byte of textEncoder.encode(key)) {
      value ^= BigInt(byte);
      value = value * EXTERNAL_HASH_PRIME & UINT64_MASK;
    }
    return new _ExternalKey(value & EXTERNAL_KEY_MASK | EXTERNAL_KEY_MIN, externalKeyToken);
  }
  get value() {
    return __classPrivateFieldGet(this, _ExternalKey_value, "f");
  }
  toString() {
    return __classPrivateFieldGet(this, _ExternalKey_value, "f").toString();
  }
};
_ExternalKey_value = /* @__PURE__ */ new WeakMap();
function is_external_key(key) {
  return key instanceof ExternalKey && isExternalKeyValue(key.value);
}
function resolveExternalKey(key) {
  if (!is_external_key(key)) {
    if (typeof key === "string") {
      throw new Error(`${SDK_NAME} external envelope operations require ExternalKey; call external_key(...) first`);
    }
    throw new Error(`${SDK_NAME} external key must be a value returned by external_key()`);
  }
  return key.value;
}
function resolvePayloadClass(payloadType) {
  if (typeof payloadType !== "function") {
    throw new Error(`${SDK_NAME} selector must be a generated payload class or ExternalKey`);
  }
  const id = _CLASS_TO_ID.get(payloadType);
  if (id === void 0) {
    throw new Error(`unknown ${SDK_NAME} payload type: ${payloadType.name}`);
  }
  return id;
}
function resolveNativePayload(value) {
  const id = _CLASS_TO_ID.get(value.constructor);
  if (id === void 0) {
    throw new Error(`unknown ${SDK_NAME} payload type: ${value.constructor.name}`);
  }
  return id;
}
function copyBlob(payload) {
  const blobArray = payload.blobArray();
  if (blobArray) {
    return new Uint8Array(blobArray);
  }
  const len = payload.blobLength();
  const out = new Uint8Array(len);
  for (let i = 0; i < len; i += 1) {
    out[i] = payload.blob(i) ?? 0;
  }
  return out;
}
function copyBytes(data) {
  const bytes = data instanceof Uint8Array ? data : new Uint8Array(data);
  return new Uint8Array(bytes);
}
function packNativePayload(id, value) {
  const info = _TYPE_REGISTRY.get(id);
  if (!info) {
    throw new Error(`unknown ${SDK_NAME} payload id: ${id}`);
  }
  const builder = new Builder(1024);
  const offset = value.pack(builder);
  builder.finish(offset, info.file_identifier);
  return builder.asUint8Array();
}
var Envelope = class {
  constructor(packet) {
    this.payloadEntries = [];
    this.validEnvelope = true;
    this.errorMessage = null;
    this.producerName = SDK_NAME;
    this.producerVersion = SDK_VERSION;
    this.producerSchemaDigest = SCHEMA_SET_SHA256;
    if (packet !== void 0) {
      this.load(packet);
    }
  }
  load(packet) {
    this.payloadEntries = [];
    this.validEnvelope = false;
    this.errorMessage = null;
    this.producerName = "";
    this.producerVersion = "";
    this.producerSchemaDigest = "";
    const bytes = packet instanceof Uint8Array ? packet : new Uint8Array(packet);
    try {
      const bb = new ByteBuffer(bytes);
      if (!WireEnvelope.bufferHasIdentifier(bb)) {
        this.errorMessage = `invalid ${SDK_NAME} envelope file_identifier`;
        return;
      }
      const envelope = WireEnvelope.getRootAsWireEnvelope(bb);
      this.producerName = envelope.producerSdkName() ?? "";
      this.producerVersion = envelope.producerSdkVersion() ?? "";
      this.producerSchemaDigest = envelope.producerSchemaSetSha256() ?? "";
      const count = envelope.payloadsLength();
      for (let i = 0; i < count; i += 1) {
        const payload = envelope.payloads(i, new WirePayload());
        if (payload === null) {
          continue;
        }
        const id = payload.id();
        this.payloadEntries.push({
          id,
          blob: copyBlob(payload)
        });
      }
      this.validEnvelope = true;
    } catch (error2) {
      this.payloadEntries = [];
      this.errorMessage = `invalid ${SDK_NAME} envelope: ${String(error2)}`;
    }
  }
  // state
  valid() {
    return this.validEnvelope;
  }
  error() {
    return this.errorMessage;
  }
  producerSdkName() {
    return this.producerName;
  }
  producerSdkVersion() {
    return this.producerVersion;
  }
  producerSchemaSetSha256() {
    return this.producerSchemaDigest;
  }
  producerIdentity() {
    if (this.producerName !== SDK_NAME)
      return ProducerIdentityStatus.NameMismatch;
    const version = SEMANTIC_VERSION_PATTERN.exec(this.producerVersion);
    if (!version || version[0] !== this.producerVersion) {
      return ProducerIdentityStatus.VersionMismatch;
    }
    if (this.producerVersion === SDK_VERSION)
      return ProducerIdentityStatus.ExactMatch;
    if (version[1] === SDK_VERSION.split(".")[0]) {
      return ProducerIdentityStatus.CompatibleMatch;
    }
    return ProducerIdentityStatus.VersionMismatch;
  }
  empty() {
    return this.size() === 0;
  }
  size() {
    if (!this.validEnvelope)
      return 0;
    return this.payloadEntries.length;
  }
  count(selector) {
    if (!this.validEnvelope)
      return 0;
    if (is_external_key(selector)) {
      const id2 = resolveExternalKey(selector);
      return this.payloadEntries.filter((entry) => entry.id === id2).length;
    }
    const id = resolvePayloadClass(selector);
    return this.payloadEntries.filter((entry) => {
      if (entry.id !== id)
        return false;
      return this.decodePayloadEntry(id, entry.blob) !== null;
    }).length;
  }
  // query
  contains(selector) {
    return this.count(selector) > 0;
  }
  // access
  decodePayloadEntry(id, blob) {
    const info = _TYPE_REGISTRY.get(id);
    if (!info)
      return null;
    const blobCopy = new Uint8Array(blob);
    if (info.verify && !info.verify(blobCopy))
      return null;
    try {
      return info.decode(blobCopy);
    } catch {
      return null;
    }
  }
  valueAtId(id, index) {
    if (!this.validEnvelope)
      return null;
    let seen = 0;
    for (const entry of this.payloadEntries) {
      if (entry.id !== id)
        continue;
      const value = this.decodePayloadEntry(id, entry.blob);
      if (value === null)
        continue;
      if (seen === index)
        return value;
      seen += 1;
    }
    return null;
  }
  externalValueAtId(id, index) {
    if (!this.validEnvelope)
      return null;
    let seen = 0;
    for (const entry of this.payloadEntries) {
      if (entry.id !== id)
        continue;
      if (seen === index)
        return new Uint8Array(entry.blob);
      seen += 1;
    }
    return null;
  }
  get(selector, index = 0) {
    if (is_external_key(selector)) {
      return this.externalValueAtId(resolveExternalKey(selector), index);
    }
    const id = resolvePayloadClass(selector);
    return this.valueAtId(id, index);
  }
  *for_each(selector) {
    if (is_external_key(selector)) {
      const id2 = resolveExternalKey(selector);
      if (!this.validEnvelope)
        return;
      for (const entry of this.payloadEntries) {
        if (entry.id === id2)
          yield new Uint8Array(entry.blob);
      }
      return;
    }
    const id = resolvePayloadClass(selector);
    if (!this.validEnvelope)
      return;
    for (const entry of this.payloadEntries) {
      if (entry.id !== id)
        continue;
      const value = this.decodePayloadEntry(id, entry.blob);
      if (value !== null)
        yield value;
    }
  }
  add(value, blob) {
    if (!this.validEnvelope) {
      throw new Error(`cannot add to invalid ${SDK_NAME} envelope: ${this.errorMessage ?? "unknown error"}`);
    }
    if (is_external_key(value)) {
      if (blob === void 0) {
        throw new Error(`${SDK_NAME} external add requires a byte buffer`);
      }
      this.payloadEntries.push({
        id: resolveExternalKey(value),
        blob: copyBytes(blob)
      });
      return;
    }
    if (blob !== void 0) {
      throw new Error(`${SDK_NAME} external add requires ExternalKey; call external_key(...) first`);
    }
    const id = resolveNativePayload(value);
    this.payloadEntries.push({
      id,
      blob: packNativePayload(id, value)
    });
  }
  serialize() {
    if (!this.validEnvelope) {
      throw new Error(`cannot serialize invalid ${SDK_NAME} envelope: ${this.errorMessage ?? "unknown error"}`);
    }
    const builder = new Builder(1024);
    const payloadOffsets = this.payloadEntries.map((entry) => {
      const blobOffset = WirePayload.createBlobVector(builder, entry.blob);
      return WirePayload.createWirePayload(builder, entry.id, blobOffset);
    });
    const payloadsOffset = WireEnvelope.createPayloadsVector(builder, payloadOffsets);
    const producerNameOffset = builder.createString(SDK_NAME);
    const producerVersionOffset = builder.createString(SDK_VERSION);
    const producerSchemaDigestOffset = builder.createString(SCHEMA_SET_SHA256);
    const envelopeOffset = WireEnvelope.createWireEnvelope(builder, payloadsOffset, producerNameOffset, producerVersionOffset, producerSchemaDigestOffset);
    WireEnvelope.finishWireEnvelopeBuffer(builder, envelopeOffset);
    return builder.asUint8Array();
  }
};

// development/web/src/mask-data.js
function validBitmap(data) {
  const bytes = data?.encoding === BitmapEncoding.Uint8 ? 1 : data?.encoding === BitmapEncoding.Uint32LE ? 4 : 0;
  return bytes > 0 && validImageSpace(data.space) && Number.isInteger(data.width) && data.width > 0 && data.width <= 4294967295 && Number.isInteger(data.height) && data.height > 0 && data.height <= 4294967295 && Number.isSafeInteger(data.width * data.height * bytes) && data.pixels instanceof Uint8Array && data.pixels.length === data.width * data.height * bytes;
}
function validMaskMetadata(data, type) {
  if (!validBitmap(data)) return false;
  if (type === "SegmentationMask") return data.encoding === BitmapEncoding.Uint8 && [OpacityMeaning.BackgroundOpacity, OpacityMeaning.RegionOpacity].includes(data.meaning);
  const identified = typeof data.labelSet === "string" && data.labelSet.length > 0;
  if (type === "SemanticSegmentationMask") return identified && (data.voidValue == null || Number.isInteger(data.voidValue) && data.voidValue >= 0 && data.voidValue <= (data.encoding === BitmapEncoding.Uint8 ? 255 : 4294967295));
  if (type !== "InstanceSegmentationMask" || data.encoding !== BitmapEncoding.Uint8) return false;
  if (data.classId != null && (!identified || !Number.isInteger(data.classId) || data.classId < 0 || data.classId > 4294967295)) return false;
  if (data.confidence != null && (!Number.isFinite(data.confidence) || data.confidence < 0 || data.confidence > 1)) return false;
  if (data.box && (!imageBox(data.box) || String(data.box.space.frameId) !== String(data.space.frameId) || data.box.space.width !== data.space.width || data.box.space.height !== data.space.height)) return false;
  return true;
}
function validMask(data, type) {
  return validMaskMetadata(data, type) && (type !== "InstanceSegmentationMask" || data.pixels.every((value) => value <= 1));
}
function maskData(item) {
  const bitmap = item?.bitmap;
  return {
    width: bitmap?.width,
    height: bitmap?.height,
    encoding: bitmap?.encoding,
    pixels: bitmap?.pixels != null ? Uint8Array.from(bitmap.pixels) : void 0,
    space: bitmap?.space,
    meaning: item?.meaning,
    labelSet: item?.labelSet,
    voidValue: item?.voidValue,
    classId: item?.classId,
    confidence: item?.confidence,
    box: item?.box
  };
}

// development/web/src/embedding-data.js
function usableEmbedding({ space, values }) {
  return typeof space?.id === "string" && space.id.length > 0 && space.metric === EmbeddingMetric.Cosine && Array.isArray(values) && space.dimensions === values.length && values.length > 0 && values.every(Number.isFinite) && values.some((value) => value !== 0);
}

// development/web/src/frame-results.js
var FRAME_RESULTS_ENCODING = "perception-frame-results+base64";
var FrameResultsDecodeError = class extends Error {
};
function text(value) {
  if (value === null || value === void 0) return "";
  if (value instanceof Uint8Array) return new TextDecoder().decode(value);
  return String(value);
}
function identifier(value) {
  return typeof value === "bigint" ? value.toString() : String(value || 0);
}
function objectData(object) {
  return {
    uuid: identifier(object?.id),
    parentUuid: identifier(object?.parentId),
    creationTsNs: identifier(object?.creationTsNs)
  };
}
function layerData(layer2) {
  const producer = layer2?.producer;
  return {
    engine: text(layer2?.engine),
    model: text(layer2?.model),
    tags: text(layer2?.tags),
    inferElementId: text(layer2?.inferElementId),
    labelFamily: text(layer2?.labelFamily),
    compositingMode: text(layer2?.compositingMode),
    producer: producer ? {
      instanceId: text(producer.instanceId),
      component: text(producer.component),
      implementation: text(producer.implementation)
    } : null
  };
}
function layer(payload, payloadType, detections) {
  return {
    ...layerData(payload.layer),
    payloadType,
    payload,
    count: detections.length,
    status: detections.length ? "available" : "empty",
    detections
  };
}
function boxData(item) {
  const geometry = imageBox(item.box);
  return {
    ...objectData(item.object),
    x: Number(item.box?.x ?? 0),
    y: Number(item.box?.y ?? 0),
    width: Number(item.box?.width ?? 0),
    height: Number(item.box?.height ?? 0),
    ...geometry,
    spatialValid: geometry !== null,
    confidence: item.confidence,
    classId: item.classId,
    text: text(item.text)
  };
}
function candidateData(candidate) {
  return {
    confidence: candidate.confidence,
    classId: candidate.classId,
    text: text(candidate.text)
  };
}
function addPayloadLayers(envelope, payloadType, name, mapper, layers) {
  for (const payload of envelope.for_each(payloadType)) {
    try {
      layers.push(layer(payload, name, mapper(payload)));
    } catch {
      layers.push({ ...layer(payload, name, []), status: "invalid" });
    }
  }
}
var classificationMappers = /* @__PURE__ */ new Map([
  ["Classifications", (payload) => payload.classifications.map((item) => ({ type: "Classification", data: {
    ...objectData(item.object),
    candidates: item.candidates.map(candidateData),
    labelSet: text(item.labelSet),
    kind: item.kind,
    subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
    observedImage: observedImageData(item.observedImage)
  } }))],
  ["CameraContacts", (payload) => payload.contacts.map((item) => ({ type: "CameraContact", data: {
    ...objectData(item.object),
    subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
    result: item.result ? {
      inContact: item.result.inContact,
      modelClassIndex: item.result.modelClassIndex,
      confidence: item.result.confidence
    } : null
  } }))],
  ["PersonPresences", (payload) => payload.presences.map((item) => ({ type: "PersonClassification", data: {
    ...objectData(item.object),
    observedImage: observedImageData(item.observedImage),
    result: item.result ? {
      personPresent: item.result.personPresent,
      yesScore: item.result.yesScore,
      noScore: item.result.noScore
    } : null,
    subjectUuid: item.subjectId == null ? null : identifier(item.subjectId)
  } }))]
]);
classificationMappers.set("ScopedPersonPresences", classificationMappers.get("PersonPresences"));
function observedImageData(space) {
  return space == null ? null : {
    frameId: identifier(space.frameId),
    frameWidth: space.width,
    frameHeight: space.height,
    x: space.originX,
    y: space.originY,
    width: space.extentWidth,
    height: space.extentHeight,
    spatialValid: validImageSpace(space)
  };
}
function addClassificationLayers(packet, layers) {
  const wire = WireEnvelope.getRootAsWireEnvelope(new ByteBuffer(packet));
  for (let index = 0; index < wire.payloadsLength(); index++) {
    const entry = wire.payloads(index);
    const info = entry && _TYPE_REGISTRY.get(entry.id());
    const mapper = classificationMappers.get(info?.root_type);
    if (!mapper) continue;
    const blob = entry.blobArray();
    if (!blob) continue;
    let payload;
    try {
      const copy = new Uint8Array(blob);
      if (info.verify && !info.verify(copy)) continue;
      payload = info.decode(copy);
    } catch {
      continue;
    }
    try {
      layers.push(layer(payload, info.root_type, mapper(payload)));
    } catch {
      layers.push({ ...layer(payload, info.root_type, []), status: "invalid" });
    }
  }
}
function decodeBase64(value) {
  if (typeof value !== "string" || !value || value.length % 4 !== 0) {
    throw new FrameResultsDecodeError("missing or invalid frame_results_packet_b64");
  }
  if (!/^[A-Za-z0-9+/]*={0,2}$/.test(value)) {
    throw new FrameResultsDecodeError("invalid frame_results_packet_b64");
  }
  let decoded;
  try {
    decoded = atob(value);
  } catch (error2) {
    throw new FrameResultsDecodeError("invalid frame_results_packet_b64", { cause: error2 });
  }
  const bytes = new Uint8Array(decoded.length);
  for (let index = 0; index < decoded.length; index++) bytes[index] = decoded.charCodeAt(index);
  return bytes;
}
function decodeFrameResultsMessage(message2) {
  if (message2?.frame_results_encoding !== FRAME_RESULTS_ENCODING) {
    throw new FrameResultsDecodeError(
      `unsupported frame_results_encoding: ${String(message2?.frame_results_encoding)}`
    );
  }
  const packet = decodeBase64(message2.frame_results_packet_b64);
  const envelope = new Envelope(packet);
  if (!envelope.valid()) {
    throw new FrameResultsDecodeError(
      `invalid frame results packet: ${envelope.error() || "unknown error"}`
    );
  }
  const producerIdentity = envelope.producerIdentity();
  if (![ProducerIdentityStatus.ExactMatch, ProducerIdentityStatus.CompatibleMatch].includes(producerIdentity)) {
    throw new FrameResultsDecodeError(
      `incompatible frame results producer identity: ${producerIdentity}`
    );
  }
  const wire = WireEnvelope.getRootAsWireEnvelope(new ByteBuffer(packet));
  let identityCount = 0;
  for (let index = 0; index < wire.payloadsLength(); index++) {
    const entry = wire.payloads(index);
    if (entry && _TYPE_REGISTRY.get(entry.id())?.root_type === "FrameIdentity") identityCount++;
  }
  const identities = [...envelope.for_each(FrameIdentityT)];
  if (identityCount > 1 || identities.length !== identityCount || identityCount === 1 && identities[0].frameId == null) {
    throw new FrameResultsDecodeError("invalid FrameIdentity: expected one root with a frame_id");
  }
  const frameId = identityCount ? identities[0].frameId.toString() : null;
  const frameCounter = frameId === null ? message2.frame_counter : Number(frameId);
  const layers = [];
  const performance2 = [];
  const exclusions = Array.from(envelope.for_each(FilteredDetectionsT));
  addPayloadLayers(envelope, AudioWindowsT, "AudioWindows", (payload) => payload.windows.map((item) => ({
    type: "AudioWindow",
    data: {
      ...objectData(item.object),
      sourceId: text(item.sourceId),
      sessionId: text(item.sessionId),
      segmentIndex: identifier(item.segmentIndex),
      sampleRateHz: item.sampleRateHz,
      windowStartSample: identifier(item.windowStartSample),
      windowEndSample: identifier(item.windowEndSample),
      windowStartTsNs: item.windowStartTsNs == null ? null : identifier(item.windowStartTsNs),
      windowEndTsNs: item.windowEndTsNs == null ? null : identifier(item.windowEndTsNs),
      discontinuity: item.discontinuity
    }
  })), layers);
  addPayloadLayers(envelope, FrameContextT, "FrameContext", (payload) => {
    const detections = [];
    if (payload.video) {
      detections.push({
        type: "VideoFrame",
        data: {
          ...objectData(payload.video.object),
          originalWidth: Number(payload.video.originalWidth),
          originalHeight: Number(payload.video.originalHeight),
          presentationTsNs: payload.video.presentationTsNs === null ? null : identifier(payload.video.presentationTsNs)
        }
      });
    }
    if (payload.audio) {
      const audio = payload.audio;
      detections.push({ type: "AudioFrame", data: {
        ...objectData(audio.object),
        originalChannels: identifier(audio.originalChannels),
        originalFrequency: identifier(audio.originalFrequency),
        originalSampleCount: identifier(audio.originalSampleCount),
        cutLeftSampleCount: identifier(audio.cutLeftSampleCount),
        cutRightSampleCount: identifier(audio.cutRightSampleCount),
        presentationTsNs: audio.presentationTsNs == null ? null : identifier(audio.presentationTsNs)
      } });
    }
    return detections;
  }, layers);
  addPayloadLayers(envelope, BoxDetectionsT, "BoxDetections", (payload) => payload.detections.map((item) => ({ type: "Rect", data: boxData(item) })), layers);
  addPayloadLayers(envelope, InferenceRegionT, "InferenceRegion", (payload) => [{
    type: "InferenceRegion",
    data: {
      explicitlyConfigured: payload.explicitlyConfigured,
      frameId: identifier(payload.space?.frameId),
      frameWidth: payload.space?.width,
      frameHeight: payload.space?.height,
      x: payload.space?.originX,
      y: payload.space?.originY,
      width: payload.space?.extentWidth,
      height: payload.space?.extentHeight,
      spatialValid: validImageSpace(payload.space)
    }
  }], layers);
  addPayloadLayers(envelope, ObjectTracksT, "ObjectTracks", (payload) => payload.tracks.map((item) => {
    const trackingValid = validTrack(item);
    return {
      type: "Rect",
      data: {
        ...boxData(item),
        sourceId: item.sourceId == null ? null : identifier(item.sourceId),
        sourceFrameIndex: item.sourceFrameIndex == null ? null : identifier(item.sourceFrameIndex),
        identity: identityData(item.identity),
        sample: sampleData(item.sample),
        association: item.association,
        sourceConfidence: item.sourceConfidence,
        confidence: item.sourceConfidence,
        displayText: trackLabel(item, payload.displayIdentity),
        trackingValid,
        spatialValid: trackingValid
      }
    };
  }), layers);
  addClassificationLayers(packet, layers);
  addPayloadLayers(envelope, GazeMeasurementsT, "GazeMeasurements", (payload) => payload.measurements.map((item) => ({
    type: "GazeMeasurement",
    data: {
      ...objectData(item.object),
      subjectUuid: item.subjectId == null ? null : identifier(item.subjectId),
      confidence: item.confidence,
      angles: item.angles ? {
        yawDegrees: item.angles.yawDegrees,
        pitchDegrees: item.angles.pitchDegrees
      } : null
    }
  })), layers);
  addPayloadLayers(envelope, TrackTracesT, "TrackTraces", (payload) => payload.traces.map((item) => ({
    type: "TrackTrace",
    data: {
      ...objectData(item.object),
      identity: identityData(item.identity),
      trackingValid: validTrace(item),
      spatialValid: validImageSpace(item.space),
      frameWidth: item.space?.width,
      frameHeight: item.space?.height,
      points: validImageSpace(item.space) ? item.points.map((point) => point && Number.isFinite(point.x) && Number.isFinite(point.y) ? { ...imagePoint(point.x, point.y, item.space), sample: sampleData(point.sample) } : null) : []
    }
  })), layers);
  for (const [root2, type] of [
    [SegmentationMasksT, "SegmentationMask"],
    [SemanticSegmentationMasksT, "SemanticSegmentationMask"],
    [InstanceSegmentationMasksT, "InstanceSegmentationMask"]
  ]) {
    addPayloadLayers(envelope, root2, type + "s", (payload) => payload.masks.map((item) => ({
      type,
      data: { ...objectData(item?.object), ...maskData(item) }
    })), layers);
  }
  addPayloadLayers(envelope, PromptAssociationT, "PromptAssociation", (payload) => [{
    type: "PromptAssociation",
    data: {
      sessionId: text(payload.sessionId),
      requestId: identifier(payload.request?.requestId),
      revision: identifier(payload.request?.revision),
      inferenceInstance: text(payload.request?.destination?.inferenceInstance),
      sourceName: text(payload.request?.destination?.sourceName),
      application: payload.request?.application,
      parentId: identifier(payload.parentId),
      matches: (payload.matches || []).map((match) => ({ objectId: identifier(match.objectId), groupId: text(match.groupId) }))
    }
  }], layers);
  addPayloadLayers(envelope, ObjectEmbeddingsT, "ObjectEmbeddings", (payload) => payload.embeddings.map((item) => {
    const data = {
      ...objectData(item?.object),
      values: [...item?.values || []],
      space: item?.space ? { id: text(item.space.id), dimensions: item.space.dimensions, metric: item.space.metric } : null,
      subjectUuid: item?.subjectId == null ? null : identifier(item.subjectId)
    };
    return { type: "ObjectEmbedding", data: { ...data, usable: usableEmbedding(data) } };
  }), layers);
  for (const [root2, name, probability, decision] of [
    [VoiceActivityDetectionsT, "VoiceActivityDetection", "speechProbability", "speechActive"],
    [TurnDetectionsT, "TurnDetection", "turnProbability", "turnComplete"]
  ]) {
    addPayloadLayers(envelope, root2, name + "s", (payload) => payload.detections.map((item) => {
      const data = {
        ...objectData(item.object),
        [probability]: item[probability],
        [decision]: item[decision],
        windowStartSample: identifier(item.windowStartSample),
        windowEndSample: identifier(item.windowEndSample),
        windowStartTsNs: item.windowStartTsNs == null ? null : identifier(item.windowStartTsNs),
        windowEndTsNs: item.windowEndTsNs == null ? null : identifier(item.windowEndTsNs),
        discontinuity: item.discontinuity
      };
      return { type: name, data: { ...data, usable: validAudioResult(data, probability, decision) } };
    }), layers);
  }
  for (const payload of envelope.for_each(PerformanceMeasurementsT)) {
    const data = {
      pixelFormat: text(payload.pixelFormat),
      producer: layerData({ producer: payload.producer }).producer,
      timings: payload.timings.filter(Boolean).map((timing) => ({
        scopeId: text(timing.scopeId),
        name: text(timing.name),
        meanMs: timing.meanMs,
        p95Ms: timing.p95Ms
      })),
      frameRate: payload.frameRate ? { fps: payload.frameRate.fps } : null
    };
    performance2.push(data);
    layers.push({
      ...layer(payload, "PerformanceMeasurements", [{ type: "PerformanceMeasurements", data }]),
      producer: data.producer
    });
  }
  const subjects = /* @__PURE__ */ new Map();
  const videoFrames = /* @__PURE__ */ new Map();
  for (const output of layers) for (const item of output.detections) {
    if (!["AudioWindow", "AudioFrame", "VideoFrame", "Rect"].includes(item.type)) continue;
    if (!item.data.uuid || item.data.uuid === "0") continue;
    if (!subjects.has(item.data.uuid)) subjects.set(item.data.uuid, []);
    subjects.get(item.data.uuid).push(item);
    if (item.type === "VideoFrame") {
      if (!videoFrames.has(item.data.uuid)) videoFrames.set(item.data.uuid, []);
      videoFrames.get(item.data.uuid).push(item);
    }
  }
  for (const candidates of subjects.values()) {
    if (candidates.length > 1) {
      for (const item of candidates)
        if (item.type === "AudioWindow") item.data.ambiguousSubject = true;
    }
  }
  const regionProducers = /* @__PURE__ */ new Map();
  for (const output of layers.filter((output2) => output2.payloadType === "InferenceRegion")) {
    const producer = output.producer?.instanceId;
    regionProducers.set(producer, (regionProducers.get(producer) || 0) + 1);
  }
  for (const output of layers) for (const item of output.detections) {
    if (item.type === "InferenceRegion") {
      const data = item.data;
      const candidates2 = videoFrames.get(data.frameId) || [];
      const frame = candidates2.length === 1 && candidates2[0].type === "VideoFrame" ? candidates2[0].data : null;
      data.spatialValid = Boolean(data.spatialValid && typeof data.explicitlyConfigured === "boolean" && output.producer?.instanceId && output.producer?.component === "gstreamer/opkinfer" && regionProducers.get(output.producer.instanceId) === 1 && frame && frame.originalWidth === data.frameWidth && frame.originalHeight === data.frameHeight && [data.x, data.y, data.width, data.height].every(Number.isInteger) && (data.explicitlyConfigured || data.x === 0 && data.y === 0 && data.width === data.frameWidth && data.height === data.frameHeight));
      if (!data.spatialValid) output.status = "invalid";
    }
    if (!["Classification", "PersonClassification"].includes(item.type)) continue;
    const observed = item.data.observedImage;
    if (observed) {
      const frames = videoFrames.get(observed.frameId) || [];
      observed.spatialValid = Boolean(observed.spatialValid && (!frames.length || frames.length === 1 && frames[0].type === "VideoFrame" && frames[0].data.originalWidth === observed.frameWidth && frames[0].data.originalHeight === observed.frameHeight));
    }
    if (item.data.subjectUuid == null) continue;
    const candidates = subjects.get(item.data.subjectUuid) || [];
    const subject = candidates.length === 1 ? candidates[0] : null;
    const valid = subject?.type === "AudioWindow" ? item.type === "Classification" && validAudioWindow(subject.data) : subject?.type === "VideoFrame" ? subject.data.originalWidth > 0 && subject.data.originalHeight > 0 : subject?.type === "Rect" && subject.data.spatialValid && subject.data.trackingValid !== false;
    item.data.subject = subject ? { type: subject.type, data: subject.data, valid: Boolean(valid) } : null;
  }
  return {
    frame_counter: Number.isSafeInteger(frameCounter) ? frameCounter : void 0,
    frame_results: {
      frame_id: frameId,
      layers,
      performance: performance2,
      exclusions: exclusions.map((record) => ({
        source: text(record.sourceProducer),
        payloadType: text(record.sourcePayloadType),
        ids: record.filteredObjectIds.map(identifier)
      })),
      unsupportedPayloadCount: envelope.size() - layers.length - identityCount - exclusions.length
    }
  };
}

// development/web/src/metadata-ws.js
var WS_PROTO2 = location.protocol === "https:" ? "wss" : "ws";
var WS_HOST2 = location.hostname;
var DEFAULT_METADATA_PORT = 8002;
var RECONNECT_DELAY_MS = 1500;
var RECONNECT_DELAY_MAX_MS = 15e3;
var BACKOFF_FACTOR = 1.2;
function metadataUrl() {
  const config = window.OPK_CONFIG || {};
  if (config.metadataUrl) {
    return config.metadataUrl;
  }
  const port2 = config.metadataPort || DEFAULT_METADATA_PORT;
  const endpoint = config.metadataEndpoint || "/ws";
  return `${WS_PROTO2}://${WS_HOST2}:${port2}${endpoint}`;
}
function normaliseInferenceOutput(frameResults, decodeError) {
  const layers = Array.isArray(frameResults?.layers) ? frameResults.layers : [];
  return {
    decodeError,
    unsupportedPayloadCount: frameResults?.unsupportedPayloadCount || 0,
    layers: layers.map((layer2) => {
      const detections = Array.isArray(layer2?.detections) ? layer2.detections : [];
      return {
        ...layer2,
        count: Number.isFinite(layer2?.count) ? layer2.count : detections.length
      };
    })
  };
}
function normalisePerformance(frameResults) {
  return {
    measurements: Array.isArray(frameResults?.performance) ? frameResults.performance : []
  };
}
function publishMetadata(frameCounter, frameResults, decodeError = null) {
  window.dispatchEvent(new CustomEvent("metadata-message", {
    detail: {
      frame_counter: Number.isInteger(frameCounter) ? frameCounter : void 0,
      frame_results: frameResults,
      inference_output: normaliseInferenceOutput(frameResults, decodeError),
      performance: normalisePerformance(frameResults),
      decode_error: decodeError
    }
  }));
}
function handleMetadataMessage(raw) {
  let message2;
  try {
    message2 = JSON.parse(String(raw).trim());
  } catch (error2) {
    console.warn("Invalid metadata WebSocket message", error2);
    publishMetadata(void 0, null, "Invalid metadata JSON");
    return;
  }
  if (message2?.frame_results_encoding == null && message2?.frame_results_packet_b64 == null) {
    publishMetadata(message2?.frame_counter, null);
    return;
  }
  let decoded;
  try {
    decoded = decodeFrameResultsMessage(message2);
  } catch (error2) {
    console.warn("Invalid FrameResults metadata message", error2);
    publishMetadata(message2?.frame_counter, null, error2 instanceof Error ? error2.message : String(error2));
    return;
  }
  publishMetadata(decoded.frame_counter, decoded.frame_results);
}
window.addEventListener("video-frame-metadata", (event) => {
  let frame = null;
  if (event.detail) {
    try {
      frame = decodeFrameResultsMessage(event.detail).frame_results;
    } catch (error2) {
      console.warn("Invalid video frame metadata", error2);
      window.dispatchEvent(new CustomEvent("video-frame-reset", { detail: null }));
    }
  }
  window.dispatchEvent(new CustomEvent("video-frame-results", { detail: frame }));
});
var socket = null;
var reconnectDelay = RECONNECT_DELAY_MS;
function connect2() {
  if (socket && (socket.readyState === WebSocket.OPEN || socket.readyState === WebSocket.CONNECTING)) {
    return;
  }
  socket = new WebSocket(metadataUrl());
  socket.onopen = () => {
    reconnectDelay = RECONNECT_DELAY_MS;
    window.dispatchEvent(new CustomEvent("metadata-connection", { detail: { connected: true } }));
  };
  socket.onmessage = (event) => {
    handleMetadataMessage(event.data);
  };
  socket.onerror = () => {
    ;
  };
  socket.onclose = () => {
    window.dispatchEvent(new CustomEvent("metadata-connection", { detail: { connected: false } }));
    window.setTimeout(() => {
      reconnectDelay = Math.min(reconnectDelay * BACKOFF_FACTOR, RECONNECT_DELAY_MAX_MS);
      connect2();
    }, reconnectDelay);
  };
}
connect2();

// development/web/src/overlay-image.js
function validLocalImage(value) {
  return typeof value === "string" && (value === "" || value.length <= 2e6 && /^data:image\/(png|jpeg|webp);base64,[A-Za-z0-9+/]+={0,2}$/.test(value));
}
async function loadLocalImage(file) {
  if (!["image/png", "image/jpeg", "image/webp"].includes(file.type) || file.size > 10 * 1024 * 1024) {
    throw new Error("Choose a PNG, JPEG or WebP image up to 10 MiB.");
  }
  let image;
  try {
    image = await createImageBitmap(file);
    if (!image.width || !image.height || image.width * image.height > 4e7) {
      throw new Error("Invalid image dimensions");
    }
    const scale = Math.min(1, 1920 / Math.max(image.width, image.height));
    const canvas3 = document.createElement("canvas");
    canvas3.width = Math.max(1, Math.round(image.width * scale));
    canvas3.height = Math.max(1, Math.round(image.height * scale));
    canvas3.getContext("2d").drawImage(image, 0, 0, canvas3.width, canvas3.height);
    const data = canvas3.toDataURL("image/webp", 0.85);
    if (!validLocalImage(data)) throw new Error("Image is too large to save");
    return data;
  } catch {
    throw new Error("Could not prepare this image. Choose a smaller, valid raster image.");
  } finally {
    image?.close();
  }
}

// development/web/src/overlay-feature.js
var STYLE_CONTROLS = [
  { key: "color", label: "Color", type: "color", value: "#ffffff" },
  { key: "opacity", label: "Opacity", type: "range", min: 0, max: 1, step: 0.01, value: 1 }
];
function defineFeature({ controls = STYLE_CONTROLS, defaults = {}, resolve: resolve5 = (result) => result, reason, ...definition }) {
  return {
    ...definition,
    controls,
    defaults(source) {
      const settings = Object.fromEntries(controls.map((control) => [control.key, control.value]));
      return {
        ...settings,
        ...typeof defaults === "function" ? defaults(source) : defaults
      };
    },
    discover(catalog) {
      return [...catalog.values()].filter(definition.accepts);
    },
    validateSettings(settings) {
      if (!settings || typeof settings !== "object" || Array.isArray(settings)) return null;
      const result = {};
      for (const control of controls) {
        const value = Object.hasOwn(settings, control.key) ? settings[control.key] : control.value;
        const valid = control.type === "checkbox" ? typeof value === "boolean" : control.type === "color" ? typeof value === "string" && /^#[0-9a-f]{6}$/i.test(value) : control.type === "select" ? control.options.some((option) => option.value === value) : control.type === "image" ? validLocalImage(value) : Number.isFinite(value) && value >= control.min && value <= control.max;
        if (!valid) return null;
        result[control.key] = value;
      }
      return result;
    },
    resolve(index, selection, settings) {
      if (!selection?.primary || !definition.accepts(selection.primary)) {
        return { state: "unsupported", message: "This source cannot provide the selected feature." };
      }
      if (reason) return { state: "unsupported", message: reason };
      const output = index.outputs.get(sourceKey(selection.primary));
      if (!output) return { state: "waiting", message: "Waiting for source" };
      if (output.layers.some((layer2) => layer2.status === "invalid"))
        return { state: "unsupported", message: "Source contains invalid result data.", output, items: [] };
      return resolve5({ state: "ready", message: "", output, items: output.items }, index, settings);
    }
  };
}
function resolveBoxSubjects(result, index, type, available2) {
  const items = result.items.filter((item) => item.type === type);
  const resolved = { ...result, items, attached: [] };
  let missing = false, ambiguous = false, unavailable = false;
  for (const item of items) {
    if (!available2(item.data)) {
      unavailable = true;
      continue;
    }
    const candidates = index.objects.get(objectId(item.data.subjectUuid)) || [];
    if (candidates.length > 1) ambiguous = true;
    else if (candidates.length === 1 && candidates[0].type === "Rect" && ["BoxDetections", "ObjectTracks"].includes(candidates[0].source.payloadType) && candidates[0].data.spatialValid !== false)
      resolved.attached.push({ data: item.data, parent: candidates[0].data });
    else missing = true;
  }
  if (ambiguous) return { ...resolved, state: "ambiguous", message: "Multiple subjects match; ambiguous markers are omitted." };
  if (missing) return { ...resolved, state: "partial", message: "Subject geometry is missing or invalid." };
  if (unavailable) return { ...resolved, state: "partial", message: "Measurement unavailable." };
  return resolved;
}

// development/web/src/features/bounding-boxes.js
var bounding_boxes_default = defineFeature({
  id: "bounding-boxes",
  label: "Bounding boxes",
  defaults: { color: "#ff3030" },
  accepts: (source) => ["BoxDetections", "ObjectTracks"].includes(source.payloadType),
  render({ ctx, mapper }, resolved, settings) {
    for (const { type, data } of resolved.items) {
      if (type === "Rect") drawObjectBox(ctx, data, mapper, settings.color);
    }
  }
});

// development/web/src/features/face-circles.js
var face_circles_default = defineFeature({
  id: "face-circles",
  label: "Circular markers",
  defaults: { color: "#2600ff" },
  accepts: (source) => ["BoxDetections", "ObjectTracks"].includes(source.payloadType),
  render({ ctx, mapper }, resolved, settings) {
    for (const { type, data } of resolved.items) {
      if (type === "Rect") drawFace(ctx, data, mapper, settings.color);
    }
  }
});

// development/web/src/features/tracked-objects.js
var tracked_objects_default = defineFeature({
  id: "tracked-objects",
  label: "Tracked objects",
  defaults: { color: "#ff3030" },
  accepts: (source) => source.payloadType === "ObjectTracks",
  controls: [
    { key: "boxes", label: "Boxes", type: "checkbox", value: true },
    { key: "trails", label: "Trails", type: "checkbox", value: true },
    {
      key: "shape",
      label: "Marker shape",
      type: "select",
      value: "rectangle",
      options: [{ value: "rectangle", label: "Rectangle" }, { value: "circle", label: "Circle" }]
    },
    ...STYLE_CONTROLS
  ],
  resolve(result, index, settings) {
    const items = result.items.filter((item) => item.type === "Rect" && item.data.trackingValid === true && trackKey(item.data.identity));
    const resolved = { ...result, items, trails: [] };
    if (!items.length && result.items.length) return { ...resolved, state: "partial", message: "Tracking identity or sample unavailable." };
    if (!settings.trails || !items.length) return resolved;
    let missing = false;
    let ambiguous = false;
    for (const key of new Set(items.map((item) => trackKey(item.data.identity)))) {
      const entries = index.byTrack.get(key) || [];
      const tracks = entries.filter((item) => item.source.payloadType === "ObjectTracks");
      const candidates = entries.filter((item) => item.source.payloadType === "TrackTraces" && item.type === "TrackTrace");
      if (tracks.length > 1) {
        ambiguous = true;
        continue;
      }
      if (candidates.length > 1) ambiguous = true;
      else if (candidates.length === 1 && candidates[0].data.trackingValid === true && candidates[0].data.points?.length >= 2 && traceMatchesCurrentTrack(candidates[0].data, tracks)) resolved.trails.push(candidates[0].data);
      else missing = true;
    }
    if (ambiguous) return { ...resolved, state: "ambiguous", message: "Multiple trails match a track; ambiguous trails are omitted." };
    if (missing) return { ...resolved, state: "partial", message: "Waiting for matching trail history." };
    return resolved;
  },
  render({ ctx, mapper }, resolved, settings) {
    if (settings.trails) {
      for (const trace of resolved.trails) drawTrackTrace(ctx, trace, mapper, settings.color);
    }
    if (settings.boxes) {
      const draw = settings.shape === "circle" ? drawFace : drawObjectBox;
      for (const { data } of resolved.items) draw(ctx, data, mapper, settings.color);
    }
  }
});

// development/web/src/features/movement-trails.js
var movement_trails_default = defineFeature({
  id: "movement-trails",
  label: "Movement trails",
  defaults: { color: "#ffff00" },
  accepts: (source) => source.payloadType === "TrackTraces",
  resolve(result, index) {
    const items = result.items.filter((item) => {
      const entries = index.byTrack.get(trackKey(item.data.identity)) || [];
      return item.type === "TrackTrace" && item.data.trackingValid === true && entries.filter((entry) => entry.type === "TrackTrace").length === 1 && traceMatchesCurrentTrack(item.data, entries.filter((entry) => entry.source.payloadType === "ObjectTracks"));
    });
    return items.length === result.items.length ? { ...result, items } : { ...result, items, state: "partial", message: "Invalid or ambiguous trace omitted." };
  },
  render({ ctx, mapper }, resolved, settings) {
    for (const item of resolved.items) {
      if (item.type === "TrackTrace") drawTrackTrace(ctx, item.data, mapper, settings.color);
    }
  }
});

// development/web/src/features/classifications.js
var classifications_default = defineFeature({
  id: "classifications",
  label: "Classifications",
  accepts: (source) => ["Classifications", "PersonPresences", "ScopedPersonPresences"].includes(source.payloadType),
  resolve(result) {
    let invalid = false;
    const items = result.items.map((item) => {
      if (!validClassificationContext(item.data) || item.data.observedImage && item.data.observedImage.spatialValid !== true)
        invalid = true;
      if (item.type !== "PersonClassification") return item;
      const { subject, observedImage } = item.data;
      const coverage = validClassificationContext(item.data) && subject?.type !== "AudioWindow" && observedImage?.spatialValid === true ? observedImage : null;
      return { ...item, coverage };
    });
    return { ...result, items, ...invalid || items.some((item) => item.type === "PersonClassification" && !item.coverage) ? { state: "partial", message: "Assessment subjects or coverage are missing, invalid or ambiguous; affected spatial content omitted." } : {} };
  },
  render({ ctx, mapper, layout, now }, resolved, settings) {
    for (const { type, data, layer: layer2, coverage } of resolved.items) {
      if (type === "PersonClassification" && coverage)
        drawPersonClassification(ctx, data, mapper.rect(coverage), now, settings.color, mapper.display);
      if (type !== "Classification") continue;
      if (!validClassificationContext(data)) continue;
      const observed = data.observedImage;
      if (observed && !observed.spatialValid) continue;
      let heading = classificationHeading(layer2);
      if (observed) {
        const box = mapper.rect(observed);
        ctx.strokeStyle = settings.color;
        ctx.lineWidth = 2;
        ctx.strokeRect(box.x, box.y, box.width, box.height);
        heading += ` [area ${observed.x},${observed.y} ${observed.width}x${observed.height} of ${observed.frameWidth}x${observed.frameHeight}]`;
      } else if (data.subject && data.subject.type !== "AudioWindow") heading += " [coverage unknown]";
      const right = layer2.compositingMode === "bottomRight";
      const side = right ? "right" : "left";
      layout[side] += drawClassification(
        ctx,
        data,
        mapper.display,
        settings.color,
        heading,
        right,
        layout[side]
      );
    }
  }
});

// development/web/src/features/gaze.js
var gaze_default = defineFeature({
  id: "gaze",
  label: "Gaze",
  defaults: { color: "#fafad2" },
  accepts: (source) => source.payloadType === "GazeMeasurements",
  resolve: (result, index) => resolveBoxSubjects(result, index, "GazeMeasurement", validGaze),
  render({ ctx, mapper }, resolved, settings) {
    for (const { data, parent } of resolved.attached) drawGazeVector(ctx, data, parent, mapper, settings.color);
  }
});

// development/web/src/features/camera-contact.js
var camera_contact_default = defineFeature({
  id: "camera-contact",
  label: "Camera contact",
  defaults: { color: "#66ff00" },
  accepts: (source) => source.payloadType === "CameraContacts",
  resolve: (result, index) => resolveBoxSubjects(result, index, "CameraContact", (data) => contactOutcome(data) !== null),
  render({ ctx, mapper }, resolved, settings) {
    for (const { data, parent } of resolved.attached) drawCameraContactMarker(ctx, data, parent, mapper, settings.color);
  }
});

// development/web/src/features/performance.js
var performance_default = defineFeature({
  id: "performance",
  label: "Performance text",
  accepts: (source) => source.payloadType === "PerformanceMeasurements",
  render({ ctx, layout }, resolved, settings) {
    for (const item of resolved.items) {
      if (item.type !== "PerformanceMeasurements") continue;
      for (const line of formatPerformanceLines(item.data)) {
        drawTextChip(ctx, line, 10, layout.performanceY, 16, settings.color);
        layout.performanceY += 20;
      }
    }
  }
});

// development/web/src/features/background-replacement.js
var resources = /* @__PURE__ */ new WeakMap();
function resolve(result) {
  const masks = result.items.filter((item) => item.type === "SegmentationMask");
  if (masks.length > 1) return { ...result, items: [], state: "ambiguous", message: "Expected one opacity mask." };
  if (!masks.length) return { ...result, items: [] };
  const data = masks[0].data;
  const { width, height } = data;
  if (!validMask(data, "SegmentationMask") || data.meaning !== OpacityMeaning.BackgroundOpacity || width > 8192 || height > 8192 || width * height > 16777216) {
    return { ...result, items: [], state: "unsupported", message: "Requires a valid, bounded background-opacity mask with image space." };
  }
  return { ...result, items: masks };
}
function release(overlay2) {
  const cache = resources.get(overlay2);
  if (!cache) return;
  for (const key of ["mask", "composite"]) {
    if (cache[key]) cache[key].width = cache[key].height = 0;
    delete cache[key];
  }
  delete cache.pixels;
}
function render({ ctx, canvas: canvas3, mapper, overlay: overlay2 }, resolved, settings) {
  if (!resolved.items.length) {
    release(overlay2);
    return;
  }
  const mask = resolved.items[0].data;
  let cache = resources.get(overlay2);
  if (!cache) {
    cache = {};
    resources.set(overlay2, cache);
  }
  cache.mask ?? (cache.mask = document.createElement("canvas"));
  cache.composite ?? (cache.composite = document.createElement("canvas"));
  if (cache.pixels !== mask.pixels || cache.mask.width !== mask.width || cache.mask.height !== mask.height) {
    cache.mask.width = mask.width;
    cache.mask.height = mask.height;
    const maskContext = cache.mask.getContext("2d");
    const data = maskContext.createImageData(mask.width, mask.height);
    for (let i = 0; i < mask.pixels.length; i++) data.data[i * 4 + 3] = mask.pixels[i];
    maskContext.putImageData(data, 0, 0);
    cache.pixels = mask.pixels;
  }
  const imageSource = settings.background === "image" ? settings.image : "";
  if (cache.imageSource !== imageSource) {
    cache.imageSource = imageSource;
    cache.image = imageSource ? new Image() : null;
    if (cache.image) cache.image.src = imageSource;
  }
  const { x, y, width, height } = mapper.display;
  const dpr = canvas3.width / Math.max(1, canvas3.clientWidth);
  const w = Math.max(1, Math.round(width * dpr));
  const h = Math.max(1, Math.round(height * dpr));
  if (cache.composite.width !== w || cache.composite.height !== h) {
    cache.composite.width = w;
    cache.composite.height = h;
  }
  const composite = cache.composite.getContext("2d");
  composite.globalCompositeOperation = "source-over";
  composite.clearRect(0, 0, w, h);
  composite.fillStyle = settings.color;
  composite.fillRect(0, 0, w, h);
  if (cache.image?.complete && cache.image.naturalWidth && cache.image.naturalHeight) {
    const scale = Math.max(w / cache.image.naturalWidth, h / cache.image.naturalHeight);
    const iw = cache.image.naturalWidth * scale;
    const ih = cache.image.naturalHeight * scale;
    composite.drawImage(cache.image, (w - iw) / 2, (h - ih) / 2, iw, ih);
  }
  composite.globalCompositeOperation = "destination-in";
  const space = mask.space;
  composite.drawImage(
    cache.mask,
    space.originX * w / space.width,
    space.originY * h / space.height,
    space.extentWidth * w / space.width,
    space.extentHeight * h / space.height
  );
  ctx.drawImage(cache.composite, x, y, width, height);
}
var background_replacement_default = defineFeature({
  id: "background-replacement",
  label: "Background replacement",
  renderOrder: -1,
  accepts: (source) => source.payloadType === "SegmentationMasks",
  controls: [
    { key: "background", label: "Background", type: "select", value: "color", options: [
      { value: "color", label: "Solid color" },
      { value: "image", label: "Local image" }
    ] },
    ...STYLE_CONTROLS,
    { key: "image", label: "Background image", type: "image", value: "" }
  ],
  defaults: { color: "#00ffff" },
  resolve,
  render,
  release
});

// development/web/src/features/segmentation.js
var MAX_MASK_PIXELS = 16777216;
var MAX_CLASSES = 4096;
var classKey = (id) => id ?? -1;
var CLASS_CONTROLS = [{ key: "enabled", label: "Visible", type: "checkbox", switch: true, value: true }, ...STYLE_CONTROLS];
var MASK_CONTROLS = [{ key: "opacity", label: "Opacity", type: "range", min: 0, max: 1, step: 0.01, value: 0.5 }];
function classStyle(id, settings) {
  id = classKey(id);
  const key = (id ^ id >>> 8 ^ id >>> 16 ^ id >>> 24) & 255;
  const rgb = [64 + (key & 7) * 24, 64 + (key >> 3 & 7) * 24, 64 + (key >> 6) * 48];
  const style = settings?.classes?.[id];
  return {
    enabled: true,
    opacity: 1,
    color: "#" + rgb.map((value) => value.toString(16).padStart(2, "0")).join(""),
    ...style,
    label: style?.label?.trim() || (id === -1 ? "Unclassified" : `Class ${id}`)
  };
}
function classLegend(present, settings, message2 = "") {
  const ids = /* @__PURE__ */ new Set([...present, ...Object.keys(settings?.classes || {}).map(Number)]);
  return { entries: [...ids].sort((a, b) => a - b).map((id) => ({ id, ...classStyle(id, settings), present: present.has(id) })), message: message2 };
}
function classRenderSignature(settings) {
  return JSON.stringify(Object.entries(settings.classes).map(([id, style]) => [id, style.enabled, style.color, style.opacity]));
}
function withClassSettings(feature2, minId = 0, maxId = 4294967295) {
  return { ...feature2, validateSettings(settings) {
    const result = feature2.validateSettings(settings);
    if (!result) return null;
    const classes = settings.classes === void 0 ? {} : settings.classes;
    if (!classes || typeof classes !== "object" || Array.isArray(classes) || Object.keys(classes).length > MAX_CLASSES) return null;
    result.classes = {};
    for (const [id, style] of Object.entries(classes)) {
      const value = Number(id);
      if (!Number.isInteger(value) || String(value) !== id || value < minId || value > maxId || !style || typeof style.enabled !== "boolean" || typeof style.color !== "string" || !/^#[0-9a-f]{6}$/i.test(style.color) || style.label !== void 0 && (typeof style.label !== "string" || style.label.length > 80) || !Number.isFinite(style.opacity) || style.opacity < 0 || style.opacity > 1) return null;
      result.classes[id] = { enabled: style.enabled, color: style.color, opacity: style.opacity };
      if (style.label?.trim()) result.classes[id].label = style.label.trim();
    }
    return result;
  } };
}
function maskGeometryError(mask, type) {
  const { width, height } = mask;
  if (!Number.isInteger(width) || !Number.isInteger(height) || width <= 0 || height <= 0 || width > 8192 || height > 8192 || width * height > MAX_MASK_PIXELS || !validMaskMetadata(mask, type)) {
    return { state: "unsupported", message: "Invalid or oversized mask, encoding, identity or image space." };
  }
  return null;
}
function maskValueReader(mask) {
  if (mask.encoding === BitmapEncoding.Uint8) return (index) => mask.pixels[index];
  const view = new DataView(mask.pixels.buffer, mask.pixels.byteOffset, mask.pixels.byteLength);
  return (index) => view.getUint32(index * 4, true);
}
function maskPlacement(space, display) {
  return [
    display.x + space.originX * display.width / space.width,
    display.y + space.originY * display.height / space.height,
    space.extentWidth * display.width / space.width,
    space.extentHeight * display.height / space.height
  ];
}

// development/web/src/features/semantic-segmentation.js
var presentClasses = /* @__PURE__ */ new WeakMap();
var surfaces = /* @__PURE__ */ new WeakMap();
var resolvedFrames = /* @__PURE__ */ new WeakMap();
function classesIn(mask) {
  if (!mask) return /* @__PURE__ */ new Set();
  if (!presentClasses.has(mask)) {
    const seen = /* @__PURE__ */ new Set();
    const sample = maskValueReader(mask);
    for (let i = 0; i < mask.width * mask.height; i++) {
      const id = sample(i);
      if (id !== mask.voidValue) seen.add(id);
      if (seen.size > MAX_CLASSES) break;
    }
    presentClasses.set(mask, seen);
  }
  return presentClasses.get(mask);
}
function colorize(mask, settings) {
  const colors2 = new Map([...classesIn(mask)].map((id) => {
    const style = classStyle(id, settings);
    const rgb = style.color.slice(1).match(/../g).map((hex) => parseInt(hex, 16));
    return [id, [...rgb, style.enabled ? Math.round(style.opacity * 255) : 0]];
  }));
  const rgba = new Uint8ClampedArray(mask.width * mask.height * 4);
  const sample = maskValueReader(mask);
  for (let i = 0; i < mask.width * mask.height; i++) {
    const id = sample(i);
    if (id === mask.voidValue) continue;
    const color = colors2.get(id);
    const offset = i * 4;
    rgba[offset] = color[0];
    rgba[offset + 1] = color[1];
    rgba[offset + 2] = color[2];
    rgba[offset + 3] = color[3];
  }
  return rgba;
}
function resolve2(result) {
  if (resolvedFrames.has(result.output)) return resolvedFrames.get(result.output);
  const finish = (value) => {
    resolvedFrames.set(result.output, value);
    return value;
  };
  const items = result.items.filter((item) => item.type === "SemanticSegmentationMask");
  const invalid = (state2, message2) => finish({ ...result, items: [], masks: [], present: /* @__PURE__ */ new Set(), state: state2, message: message2 });
  const masks = items.map((item) => item.data);
  if (masks.length > 512 || masks.reduce((sum, mask) => sum + (mask?.width || 0) * (mask?.height || 0), 0) > MAX_MASK_PIXELS)
    return invalid("unsupported", "Too many mask samples for this source.");
  const present = /* @__PURE__ */ new Set();
  for (const mask of masks) {
    const error2 = maskGeometryError(mask || {}, "SemanticSegmentationMask");
    if (error2) return invalid(error2.state, error2.message);
    if (["frameId", "width", "height"].some((key) => mask.space[key] !== masks[0].space[key]))
      return invalid("unsupported", "Class maps have incompatible source frames or dimensions.");
    if (mask.labelSet !== masks[0].labelSet) return invalid("unsupported", "Class maps have different label sets.");
    classesIn(mask).forEach((id) => present.add(id));
    if (present.size > MAX_CLASSES) return invalid("unsupported", `Too many classes (maximum ${MAX_CLASSES}).`);
  }
  return finish({ ...result, items, masks, present });
}
function release2(overlay2) {
  for (const surface of surfaces.get(overlay2) || []) surface.canvas.width = surface.canvas.height = 0;
  surfaces.delete(overlay2);
}
function render2({ ctx, mapper, overlay: overlay2 }, resolved, settings = resolved.settings) {
  const masks = resolved.masks || [];
  if (!masks.length) {
    release2(overlay2);
    return;
  }
  const signature = classRenderSignature(settings);
  const current = surfaces.get(overlay2) || [];
  for (let index = masks.length; index < current.length; index++)
    current[index].canvas.width = current[index].canvas.height = 0;
  current.length = masks.length;
  for (const [index, mask] of masks.entries()) {
    if (!current[index]) {
      const canvas3 = document.createElement("canvas");
      current[index] = { canvas: canvas3, context: canvas3.getContext("2d") };
    }
    const surface = current[index];
    if (surface.mask !== mask || surface.signature !== signature || surface.canvas.width !== mask.width || surface.canvas.height !== mask.height) {
      if (surface.canvas.width !== mask.width) surface.canvas.width = mask.width;
      if (surface.canvas.height !== mask.height) surface.canvas.height = mask.height;
      surface.context.putImageData(new ImageData(colorize(mask, settings), mask.width, mask.height), 0, 0);
      surface.mask = mask;
      surface.signature = signature;
    }
    ctx.imageSmoothingEnabled = false;
    ctx.drawImage(surface.canvas, ...maskPlacement(mask.space, mapper.display));
  }
  surfaces.set(overlay2, current);
}
var semantic_segmentation_default = withClassSettings(defineFeature({
  id: "semantic-segmentation",
  label: "Semantic segmentation",
  renderOrder: -1,
  accepts: (source) => source.payloadType === "SemanticSegmentationMasks",
  controls: MASK_CONTROLS,
  defaults: () => ({ classes: {} }),
  classControls: CLASS_CONTROLS,
  resolve: resolve2,
  render: render2,
  release: release2,
  legend(resolved, settings = resolved.settings) {
    const message2 = !resolved.masks?.length ? resolved.message || "No class map in the displayed frame." : "";
    return {
      ...classLegend(resolved.present || /* @__PURE__ */ new Set(), settings, message2),
      presenceLabels: ["Present in masks", "Absent from masks"]
    };
  }
}));

// development/web/src/features/instance-segmentation.js
var resolvedFrames2 = /* @__PURE__ */ new WeakMap();
var surfaces2 = /* @__PURE__ */ new WeakMap();
var MAX_TOTAL_MASK_PIXELS = 64 * 1024 * 1024;
function resolve3(result) {
  if (resolvedFrames2.has(result.output)) return resolvedFrames2.get(result.output);
  const finish = (value) => {
    resolvedFrames2.set(result.output, value);
    return value;
  };
  const invalid = (state2, message2) => finish({ ...result, items: [], state: state2, message: message2 });
  const items = result.items.filter((item) => item.type === "InstanceSegmentationMask");
  if (items.length > 512) return invalid("unsupported", "Too many instance masks (maximum 512).");
  const totalPixels = items.reduce((total, { data }) => total + (data.pixels instanceof Uint8Array ? data.pixels.length : 0), 0);
  if (totalPixels > MAX_TOTAL_MASK_PIXELS) return invalid("unsupported", `Instance masks exceed the total pixel budget (${MAX_TOTAL_MASK_PIXELS}).`);
  const validated = [];
  let frame, labelSet;
  for (const [position, item] of items.entries()) {
    const mask = item.data;
    const error2 = maskGeometryError(mask, "InstanceSegmentationMask");
    if (error2) return invalid(error2.state, error2.message);
    const { space, width, height } = mask;
    if (frame && (String(frame.frameId) !== String(space.frameId) || frame.width !== space.width || frame.height !== space.height))
      return invalid("ambiguous", "Instance masks must share one declared source frame.");
    frame = space;
    if (mask.classId != null) {
      if (labelSet && labelSet !== mask.labelSet) return invalid("ambiguous", "Instance class namespaces differ.");
      labelSet = mask.labelSet;
    }
    let left = width, right = -1, top = height, bottom = -1;
    for (let y = 0, pixelIndex = 0; y < height; y++) {
      for (let x = 0; x < width; x++, pixelIndex++) {
        const value = mask.pixels[pixelIndex];
        if (value > 1) return invalid("unsupported", "Instance masks require binary Uint8 pixels (0 or 1).");
        if (!value) continue;
        if (x < left) left = x;
        if (x > right) right = x;
        if (y < top) top = y;
        bottom = y;
      }
    }
    if (right >= 0) validated.push({ ...item, number: position + 1, bounds: { left, right, top, bottom } });
  }
  return finish({ ...result, items: validated, frame });
}
function colorize2({ data, bounds }, style) {
  const { width, height } = data;
  const rgba = new Uint8ClampedArray(width * height * 4);
  const coverage = new Uint8ClampedArray(rgba.length);
  const rgb = style.color.slice(1).match(/../g).map((hex) => parseInt(hex, 16));
  const alpha = Math.round(style.opacity * 255);
  const edge = rgb[0] * 0.299 + rgb[1] * 0.587 + rgb[2] * 0.114 >= 128 ? 0 : 255;
  const fill = [...rgb, alpha];
  const outline = [edge, edge, edge, alpha];
  const pixels = data.pixels;
  for (let y = bounds.top; y <= bounds.bottom; y++) {
    const row = y * width;
    for (let x = bounds.left; x <= bounds.right; x++) {
      const i = row + x;
      if (!pixels[i]) continue;
      const boundary = x === 0 || x === width - 1 || !pixels[i - 1] || !pixels[i + 1] || !pixels[i - width] || !pixels[i + width];
      const color = boundary ? outline : fill;
      const offset = i * 4;
      rgba[offset] = color[0];
      rgba[offset + 1] = color[1];
      rgba[offset + 2] = color[2];
      rgba[offset + 3] = color[3];
      coverage[offset + 3] = 255;
    }
  }
  return { rgba, coverage };
}
function release3(overlay2) {
  const surface = surfaces2.get(overlay2);
  if (!surface) return;
  surface.canvas.width = surface.canvas.height = 0;
  surface.raster.width = surface.raster.height = 0;
  surfaces2.delete(overlay2);
}
function render3({ ctx, mapper, overlay: overlay2 }, resolved, settings = resolved.settings) {
  if (!resolved.items?.length) {
    release3(overlay2);
    return;
  }
  const display = mapper.display;
  const dpr = ctx.getTransform().a;
  const pixelWidth = display.width * dpr, pixelHeight = display.height * dpr;
  if (![pixelWidth, pixelHeight].every((value) => Number.isFinite(value) && value > 0)) {
    release3(overlay2);
    return;
  }
  const requestedWidth = Math.max(1, Math.round(pixelWidth));
  const requestedHeight = Math.max(1, Math.round(pixelHeight));
  const scale = Math.min(
    1,
    8192 / requestedWidth,
    8192 / requestedHeight,
    Math.sqrt(MAX_MASK_PIXELS / requestedWidth / requestedHeight)
  );
  const width = Math.max(1, Math.floor(requestedWidth * scale));
  const height = Math.max(1, Math.min(Math.floor(requestedHeight * scale), Math.floor(MAX_MASK_PIXELS / width)));
  const signature = classRenderSignature(settings);
  let surface = surfaces2.get(overlay2);
  if (!surface) {
    surface = { canvas: document.createElement("canvas"), raster: document.createElement("canvas") };
    surfaces2.set(overlay2, surface);
  }
  if (surface.output !== resolved.output || surface.signature !== signature || surface.canvas.width !== width || surface.canvas.height !== height) {
    if (surface.canvas.width !== width) surface.canvas.width = width;
    if (surface.canvas.height !== height) surface.canvas.height = height;
    const composite = surface.canvas.getContext("2d");
    composite.clearRect(0, 0, width, height);
    composite.imageSmoothingEnabled = false;
    for (const item of resolved.items) {
      const style = classStyle(item.data.classId, settings);
      if (!style.enabled || style.opacity <= 0) continue;
      const pixels = colorize2(item, style);
      surface.raster.width = item.data.width;
      surface.raster.height = item.data.height;
      const raster = surface.raster.getContext("2d");
      const placement = maskPlacement(item.data.space, { x: 0, y: 0, width, height });
      raster.putImageData(new ImageData(pixels.coverage, item.data.width, item.data.height), 0, 0);
      composite.globalCompositeOperation = "destination-out";
      composite.drawImage(surface.raster, ...placement);
      raster.putImageData(new ImageData(pixels.rgba, item.data.width, item.data.height), 0, 0);
      composite.globalCompositeOperation = "source-over";
      composite.drawImage(surface.raster, ...placement);
    }
    surface.output = resolved.output;
    surface.signature = signature;
  }
  ctx.imageSmoothingEnabled = false;
  ctx.drawImage(surface.canvas, display.x, display.y, display.width, display.height);
}
function renderAnnotations({ ctx, mapper }, resolved, settings = resolved.settings) {
  if (settings.boxes) {
    for (const { data, number: number2 } of resolved.items || []) {
      const style = classStyle(data.classId, settings);
      if (!style.enabled || style.opacity <= 0) continue;
      const box = data.box && imageBox(data.box);
      if (!box) continue;
      const x = Math.max(0, box.x), y = Math.max(0, box.y);
      const width = Math.min(box.frameWidth, box.x + box.width) - x;
      const height = Math.min(box.frameHeight, box.y + box.height) - y;
      if (width <= 0 || height <= 0) continue;
      ctx.save();
      ctx.globalAlpha *= style.opacity;
      drawObjectBox(ctx, {
        ...box,
        x,
        y,
        width,
        height,
        label: `#${number2} \xB7 ${style.label}${data.confidence == null ? "" : ` \xB7 ${Math.round(data.confidence * 100)}%`}`
      }, mapper, "#ffffff");
      ctx.restore();
    }
  }
}
var instance_segmentation_default = withClassSettings(defineFeature({
  id: "instance-segmentation",
  label: "Instance segmentation",
  renderOrder: -1,
  accepts: (source) => source.payloadType === "InstanceSegmentationMasks",
  controls: [...MASK_CONTROLS, { key: "boxes", label: "Boxes and labels", type: "checkbox", value: true }],
  defaults: () => ({ classes: {} }),
  classControls: CLASS_CONTROLS,
  resolve: resolve3,
  render: render3,
  renderAnnotations,
  release: release3,
  legend(resolved, settings = resolved.settings) {
    const present = new Set((resolved.items || []).map((item) => classKey(item.data.classId)));
    return classLegend(present, settings, resolved.message || (!present.size ? "No instances in the displayed frame." : ""));
  }
}), -1, 4294967295);

// development/web/src/features/ocr.js
var resolvedFrames3 = /* @__PURE__ */ new WeakMap();
var labelLayouts = /* @__PURE__ */ new WeakMap();
var validScore = (value) => Number.isFinite(value) && value >= 0 && value <= 1;
function displayText(text3) {
  let result = "";
  let count = 0;
  for (const character of text3.trim()) {
    if (count++ === 512) {
      result += "\u2026";
      break;
    }
    result += character;
  }
  return result.replace(/\s+/gu, " ").trim();
}
function resolve4(result, index) {
  if (resolvedFrames3.has(result.output)) return resolvedFrames3.get(result.output);
  const regions = [];
  let missing = false;
  let ambiguous = false;
  let invalid = false;
  const geometry = (data) => {
    const frame = { originalWidth: data.frameWidth, originalHeight: data.frameHeight };
    const { x, y, width, height, confidence } = data;
    if (data.spatialValid !== true || !Number.isSafeInteger(frame.originalWidth) || !Number.isSafeInteger(frame.originalHeight) || frame.originalWidth <= 0 || frame.originalHeight <= 0 || ![x, y, width, height].every(Number.isFinite) || width <= 0 || height <= 0 || x >= frame.originalWidth || y >= frame.originalHeight || x + width <= 0 || y + height <= 0 || confidence != null && !validScore(confidence)) {
      invalid = true;
      return null;
    }
    const left = Math.max(0, x), top = Math.max(0, y);
    return {
      box: { x: left, y: top, width: Math.min(x + width, frame.originalWidth) - left, height: Math.min(y + height, frame.originalHeight) - top },
      frame,
      text: "",
      detectionScore: confidence,
      recognitionScore: void 0
    };
  };
  const isRecognition = result.output.source.payloadType === "Classifications";
  const items = result.items.filter((item) => item.type === (isRecognition ? "Classification" : "Rect"));
  if (items.length > 4096) {
    const failed = { ...result, items: [], regions: [], state: "unsupported", message: "Too many OCR results (maximum 4096)." };
    resolvedFrames3.set(result.output, failed);
    return failed;
  }
  if (isRecognition) {
    const groups = /* @__PURE__ */ new Map();
    for (const item of items) {
      if (item.data.kind !== ClassificationKind.RecognizedText || item.data.labelSet) {
        invalid = true;
        continue;
      }
      const id = objectId(item.data.subjectUuid);
      if (!id) {
        missing = true;
        continue;
      }
      if (!groups.has(id)) groups.set(id, []);
      groups.get(id).push(item);
    }
    for (const [id, records] of groups) {
      const parents = (index.objects.get(id) || []).filter((item) => item.source.payloadType === "BoxDetections" && item.type === "Rect");
      if (parents.length !== 1) {
        if (parents.length > 1) ambiguous = true;
        else missing = true;
        continue;
      }
      if (records.some((item) => item.data.subject === null)) {
        ambiguous = true;
        continue;
      }
      if (!geometry(parents[0].data)) continue;
      let unusableCoverage = false;
      for (const record of records) {
        if (!record.data.observedImage) {
          missing = true;
          unusableCoverage = true;
        } else if (!geometry(record.data.observedImage)) unusableCoverage = true;
      }
      if (unusableCoverage) continue;
      const observed = records[0].data.observedImage;
      if (records.some((record) => ["frameId", "frameWidth", "frameHeight", "x", "y", "width", "height", "spatialValid"].some((key) => record.data.observedImage?.[key] !== observed[key]))) {
        ambiguous = true;
        continue;
      }
      const region = geometry({ ...observed, confidence: parents[0].data.confidence });
      if (!region) continue;
      const candidates = records[0].data.candidates;
      if (records.length > 1 || Array.isArray(candidates) && candidates.length > 1) ambiguous = true;
      else if (!Array.isArray(candidates)) invalid = true;
      else if (candidates.length) {
        const candidate = candidates[0];
        if (!validCandidate(records[0].data, candidate) || typeof candidate.text !== "string") invalid = true;
        else {
          region.text = displayText(candidate.text);
          region.recognitionScore = candidate.confidence;
        }
      }
      regions.push(region);
    }
  } else {
    for (const { data } of items) {
      const region = geometry(data);
      if (!region) continue;
      if (data.text !== void 0 && typeof data.text !== "string") invalid = true;
      else region.text = displayText(data.text || "");
      regions.push(region);
    }
  }
  const resolved = { ...result, items: regions, regions };
  if (ambiguous) Object.assign(resolved, { state: "ambiguous", message: "Ambiguous OCR relationships or candidates; unambiguous regions only, conflicting text omitted." });
  else if (invalid) Object.assign(resolved, { state: regions.length ? "partial" : "unsupported", message: "Invalid OCR geometry, text, or confidence; affected content omitted." });
  else if (missing) Object.assign(resolved, { state: "partial", message: "Waiting for declared subjects and observed image coverage." });
  resolvedFrames3.set(result.output, resolved);
  return resolved;
}
function fitLabel(ctx, text3, width) {
  if (ctx.measureText(text3).width <= width) return text3;
  if (ctx.measureText("\u2026").width > width) return "";
  const characters = Array.from(text3);
  let low = 0;
  let high = characters.length;
  while (low < high) {
    const middle = Math.ceil((low + high) / 2);
    if (ctx.measureText(characters.slice(0, middle).join("") + "\u2026").width <= width) low = middle;
    else high = middle - 1;
  }
  return characters.slice(0, low).join("") + "\u2026";
}
function fitLabels(ctx, regions, settings, width) {
  return regions.map(({ text: text3, recognitionScore, detectionScore }) => {
    const scores = [];
    if (settings.regionConfidence && validScore(detectionScore)) scores.push(`Region: ${(detectionScore * 100).toFixed(1)}%`);
    if (settings.textConfidence && validScore(recognitionScore)) scores.push(`Text: ${(recognitionScore * 100).toFixed(1)}%`);
    let label = settings.text ? text3 : "";
    const scoreLabel = scores.join(" \xB7 ");
    if (scoreLabel) {
      if (label) label = fitLabel(ctx, label, width - 8 - ctx.measureText(` \xB7 ${scoreLabel}`).width);
      label = [label, scoreLabel].filter(Boolean).join(" \xB7 ");
    }
    if (label) label = fitLabel(ctx, label, width - 8);
    return { label, width: label ? ctx.measureText(label).width + 8 : 0 };
  });
}
function render4({ ctx, mapper, overlay: overlay2 }, resolved, settings) {
  const display = mapper.display;
  const fontSize = Number(settings.textSize);
  const labelHeight = fontSize + 4;
  ctx.save();
  ctx.beginPath();
  ctx.rect(display.x, display.y, display.width, display.height);
  ctx.clip();
  ctx.strokeStyle = settings.color;
  ctx.lineWidth = 2;
  ctx.font = `${fontSize}px monospace`;
  const signature = JSON.stringify([display.width, ctx.font, settings.text, settings.regionConfidence, settings.textConfidence]);
  let layout = labelLayouts.get(overlay2);
  if (!layout || layout.regions !== resolved.regions || layout.signature !== signature) {
    layout = { regions: resolved.regions, signature, labels: fitLabels(ctx, resolved.regions || [], settings, display.width) };
    labelLayouts.set(overlay2, layout);
  }
  for (const [index, region] of (resolved.regions || []).entries()) {
    const { box, frame, text: text3 } = region;
    const x = display.x + box.x * display.width / frame.originalWidth;
    const y = display.y + box.y * display.height / frame.originalHeight;
    const width = box.width * display.width / frame.originalWidth;
    const height = box.height * display.height / frame.originalHeight;
    if (settings.regions) {
      ctx.setLineDash(text3 ? [] : [4, 3]);
      ctx.strokeRect(x, y, width, height);
    }
    const { label, width: labelWidth } = layout.labels[index];
    if (!label || display.height < labelHeight) continue;
    const labelX = Math.max(display.x, Math.min(x, display.x + display.width - labelWidth));
    const preferredY = y - labelHeight - 3 >= display.y ? y - labelHeight - 3 : y + height + 3;
    const labelY = Math.max(display.y, Math.min(preferredY, display.y + display.height - labelHeight));
    drawTextChip(ctx, label, labelX, labelY, fontSize);
  }
  ctx.restore();
}
var feature = defineFeature({
  id: "ocr",
  label: "OCR",
  requiresExplicitSource: true,
  accepts: (source) => ["BoxDetections", "Classifications"].includes(source.payloadType),
  defaults: { color: "#00ffff" },
  controls: [
    { key: "regions", label: "Regions", type: "checkbox", value: true },
    { key: "text", label: "Recognized text", type: "checkbox", value: true },
    { key: "regionConfidence", label: "Region confidence", type: "checkbox", value: false },
    { key: "textConfidence", label: "Text confidence", type: "checkbox", value: false },
    ...STYLE_CONTROLS,
    { key: "textSize", label: "Text size", type: "select", value: "16", options: [12, 16, 20, 24].map((size) => ({ value: String(size), label: `${size} px` })) }
  ],
  resolve: resolve4,
  render: render4
});
var ocr_default = {
  ...feature,
  validateSettings(settings) {
    if (settings?.confidence === void 0) return feature.validateSettings(settings);
    if (typeof settings.confidence !== "boolean") return null;
    return feature.validateSettings({ regionConfidence: settings.confidence, textConfidence: settings.confidence, ...settings });
  }
};

// development/web/src/features/inference-region.js
function inferenceRegionOverlays(index, edited = null) {
  const sources = new Map((index.byPayload.get("InferenceRegion") || []).map((output) => [sourceKey(output.source), output.source]));
  return [...sources.values()].filter((source) => !edited || source.producerComponent !== "gstreamer/opkinfer" || source.producerInstanceId !== edited.producerId || source.inferElementId !== edited.inferId).map((source) => ({
    featureId: "inference-region",
    selection: { primary: source },
    enabled: true,
    settings: {},
    sourceLabel: roiStageLabel({ producerId: source.producerInstanceId, inferId: source.inferElementId })
  }));
}
var inference_region_default = defineFeature({
  id: "inference-region",
  label: "Inference region",
  requiresFreshMatch: true,
  defaults: { opacity: 1 },
  controls: [],
  accepts: (source) => source.payloadType === "InferenceRegion",
  resolve(result) {
    if (result.items.length !== 1) return {
      ...result,
      items: [],
      state: "ambiguous",
      message: "Expected one inference region from the selected source."
    };
    const { type, data } = result.items[0];
    if (type !== "InferenceRegion" || data.spatialValid !== true || typeof data.explicitlyConfigured !== "boolean" || ![data.x, data.y, data.width, data.height, data.frameWidth, data.frameHeight].every(Number.isSafeInteger) || data.x < 0 || data.y < 0 || data.width <= 0 || data.height <= 0 || data.x + data.width > data.frameWidth || data.y + data.height > data.frameHeight || !data.explicitlyConfigured && (data.x !== 0 || data.y !== 0 || data.width !== data.frameWidth || data.height !== data.frameHeight)) {
      return { ...result, items: [], state: "unsupported", message: "Inference region geometry is unavailable." };
    }
    return result;
  },
  render({ ctx, mapper, video: video6, overlay: overlay2, layout }, resolved) {
    if (!resolved.items.length || !(video6.videoWidth > 0 && video6.videoHeight > 0)) return;
    const region = resolved.items[0].data;
    const box = mapper.rect(region);
    const display = mapper.display;
    const source = resolved.output.source;
    const color = roiColor({ producerId: source.producerInstanceId, inferId: source.inferElementId });
    ctx.save();
    ctx.beginPath();
    ctx.rect(display.x, display.y, display.width, display.height);
    ctx.clip();
    ctx.strokeStyle = color;
    ctx.lineWidth = 2;
    ctx.setLineDash([]);
    ctx.strokeRect(box.x, box.y, box.width, box.height);
    const kind = region.explicitlyConfigured ? "ROI" : "Full frame";
    const label = overlay2?.sourceLabel ? `${overlay2.sourceLabel} \xB7 ${kind}` : kind;
    ctx.font = "13px monospace";
    const width = ctx.measureText(label).width + 8;
    const height = 17;
    if (width <= display.width && height <= display.height) {
      const labels = layout.roiLabels || (layout.roiLabels = /* @__PURE__ */ new Map());
      const anchor = `${box.x},${box.y}`;
      const offset = labels.get(anchor) || 0;
      labels.set(anchor, offset + height);
      const start = Math.max(display.y, Math.min(box.y + 4, display.y + display.height - height));
      const direction = start > display.y + display.height / 2 ? -1 : 1;
      const room = direction === 1 ? display.y + display.height - height - start : start - display.y;
      const preferredOffset = Math.floor(room / height) * height;
      const y = offset <= preferredOffset ? start + direction * offset : start - direction * (offset - preferredOffset);
      if (y >= display.y && y + height <= display.y + display.height) drawTextChip(
        ctx,
        label,
        Math.max(display.x, Math.min(box.x + 4, display.x + display.width - width)),
        y,
        13,
        color
      );
    }
    ctx.restore();
  }
});

// development/web/src/overlay-features.js
var OVERLAY_FEATURES = [
  bounding_boxes_default,
  face_circles_default,
  tracked_objects_default,
  movement_trails_default,
  classifications_default,
  gaze_default,
  camera_contact_default,
  performance_default,
  background_replacement_default,
  semantic_segmentation_default,
  instance_segmentation_default,
  ocr_default,
  inference_region_default
];
function featureFor(id) {
  return OVERLAY_FEATURES.find((feature2) => feature2.id === id);
}
function defaultSettings(id, source) {
  const defaults = featureFor(id)?.defaults || { color: "#ffffff", opacity: 1 };
  return typeof defaults === "function" ? defaults(source || {}) : { ...defaults };
}
function resolveOverlay(index, overlay2, { displayedFrameMatched: displayedFrameMatched2 = false } = {}) {
  const feature2 = featureFor(overlay2.featureId);
  if (!feature2) return { state: "unsupported", message: "Unknown rendering feature." };
  if (feature2.requiresFreshMatch && (displayedFrameMatched2 !== true || !index.frame)) {
    return { state: "waiting", message: "Waiting for matching video metadata", items: [] };
  }
  if (overlay2.selection.primary === null && feature2.render) return { state: "waiting", message: "Waiting for source" };
  const settings = { ...defaultSettings(feature2.id, overlay2.selection.primary), ...overlay2.settings };
  return { ...feature2.resolve(index, overlay2.selection, settings), feature: feature2, settings };
}
function overlayStatus(index, overlay2, catalog, resolved = resolveOverlay(index, overlay2)) {
  const feature2 = featureFor(overlay2.featureId);
  if (feature2?.requiresFreshMatch && !overlay2.enabled) return "Hidden";
  if (overlay2.selection.primary === null && catalog && feature2?.discover(catalog).length > (feature2?.requiresExplicitSource ? 0 : 1)) {
    return "Choose a source";
  }
  if (resolved.state === "unsupported") return `Unsupported \xB7 ${resolved.message}`;
  if (resolved.state === "waiting") return feature2?.requiresFreshMatch ? resolved.message : "Waiting for source";
  if (!overlay2.enabled) return "Hidden";
  if (resolved.state === "partial") return `Partial \xB7 ${resolved.message}`;
  if (resolved.state === "ambiguous") return `Ambiguous \xB7 ${resolved.message}`;
  return resolved.items.length ? "Ready" : "Ready \xB7 no results";
}

// development/web/src/osd-renderer.js
var rasterOwners = /* @__PURE__ */ new WeakMap();
function renderOsd(canvas3, video6, index, overlays2 = [], { now = Date.now(), displayedFrameMatched: displayedFrameMatched2 = false } = {}) {
  const dpr = window.devicePixelRatio || 1;
  const pixelWidth = Math.max(1, Math.round(canvas3.clientWidth * dpr));
  const pixelHeight = Math.max(1, Math.round(canvas3.clientHeight * dpr));
  if (canvas3.width !== pixelWidth || canvas3.height !== pixelHeight) {
    canvas3.width = pixelWidth;
    canvas3.height = pixelHeight;
  }
  const ctx = canvas3.getContext("2d");
  const width = canvas3.width / dpr;
  const height = canvas3.height / dpr;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, width, height);
  const previous = rasterOwners.get(canvas3);
  if (!index.frame) {
    previous?.forEach((feature2, overlay2) => feature2.release(overlay2));
    rasterOwners.delete(canvas3);
    return;
  }
  const mapper = createCoordinateMapper({
    canvasWidth: width,
    canvasHeight: height,
    videoWidth: video6.videoWidth,
    videoHeight: video6.videoHeight,
    perception: index.frame
  });
  const target2 = { ctx, canvas: canvas3, video: video6, mapper, layout: { left: 0, right: 0, performanceY: 10 }, now, displayedFrameMatched: displayedFrameMatched2 };
  const passes = [];
  let current;
  for (const overlay2 of overlays2) {
    if (!overlay2.enabled) continue;
    const resolved = resolveOverlay(index, overlay2, { displayedFrameMatched: displayedFrameMatched2 });
    if (["waiting", "unsupported"].includes(resolved.state) || resolved.settings.opacity <= 0) continue;
    if (resolved.feature.release) (current ?? (current = /* @__PURE__ */ new Map())).set(overlay2, resolved.feature);
    passes.push({ overlay: overlay2, resolved, method: "render", order: resolved.feature.renderOrder ?? 0 });
    if (resolved.feature.renderAnnotations) passes.push({ overlay: overlay2, resolved, method: "renderAnnotations", order: 0 });
  }
  previous?.forEach((feature2, overlay2) => {
    if (current?.get(overlay2) !== feature2) feature2.release(overlay2);
  });
  if (current) rasterOwners.set(canvas3, current);
  else rasterOwners.delete(canvas3);
  for (const { overlay: overlay2, resolved, method } of passes.sort((a, b) => a.order - b.order)) {
    ctx.save();
    try {
      ctx.globalAlpha = resolved.settings.opacity ?? 1;
      resolved.feature[method]({ ...target2, overlay: overlay2 }, resolved, resolved.settings);
    } finally {
      ctx.restore();
    }
  }
}

// development/web/src/overlays.js
var OVERLAY_STORAGE_KEY = "opk-overlays:v3";
var PREVIOUS_STORAGE_KEY = "opk-overlays:v2";
var DEFAULT_FEATURES = new Map(Object.entries({
  BoxDetections: "bounding-boxes",
  TrackTraces: "movement-trails",
  Classifications: "classifications",
  PersonPresences: "classifications",
  ScopedPersonPresences: "classifications",
  CameraContacts: "camera-contact",
  GazeMeasurements: "gaze",
  PerformanceMeasurements: "performance",
  SegmentationMasks: "background-replacement",
  SemanticSegmentationMasks: "semantic-segmentation",
  InstanceSegmentationMasks: "instance-segmentation"
}));
function normalizeOverlay(overlay2) {
  const primary = overlay2?.selection?.primary;
  if (!overlay2 || typeof overlay2.featureId !== "string" || !overlay2.featureId || typeof overlay2.enabled !== "boolean" || primary !== null && !validSource(primary)) return null;
  const feature2 = featureFor(overlay2.featureId);
  if (!overlay2.settings || typeof overlay2.settings !== "object" || Array.isArray(overlay2.settings)) return null;
  const settings = feature2 ? feature2.validateSettings(overlay2.settings) : overlay2.settings;
  if (!settings) return null;
  return { featureId: overlay2.featureId, selection: { primary: primary === null ? null : copySource(primary) }, enabled: overlay2.enabled, settings };
}
function createOverlay(featureId, source = null) {
  return { featureId, selection: { primary: source }, enabled: true, settings: defaultSettings(featureId, source) };
}
function addDefaultOverlays(overlays2, catalog, defaultSources) {
  if (!defaultSources) return false;
  let changed = false;
  for (const source of catalog.values()) {
    const key = sourceKey(source);
    const featureId = DEFAULT_FEATURES.get(source.payloadType);
    const feature2 = featureFor(featureId);
    if (!source.producerInstanceId || defaultSources.has(key) || !feature2?.render || !feature2.discover(/* @__PURE__ */ new Map([[key, source]])).length) continue;
    defaultSources.add(key);
    changed = true;
    if (overlays2.some((overlay2) => overlay2.selection.primary ? sourceKey(overlay2.selection.primary) === key : overlay2.featureId === featureId)) continue;
    overlays2.push(createOverlay(featureId, source));
  }
  return changed;
}
function bindPendingOverlays(overlays2, catalog) {
  let changed = false;
  for (const overlay2 of overlays2) {
    if (overlay2.selection.primary !== null) continue;
    const feature2 = featureFor(overlay2.featureId);
    if (!feature2?.render || feature2.requiresExplicitSource) continue;
    const sources = feature2.discover(catalog);
    if (sources.length !== 1) continue;
    overlay2.selection.primary = sources[0];
    changed = true;
  }
  return changed;
}
function loadOverlays(storage2) {
  try {
    const current = storage2.getItem(OVERLAY_STORAGE_KEY);
    const raw = current ?? storage2.getItem(PREVIOUS_STORAGE_KEY);
    if (raw === null) return { overlays: [], defaultSources: /* @__PURE__ */ new Set(), notice: "" };
    const saved = JSON.parse(raw);
    const migrating = current === null;
    if (saved?.version !== (migrating ? 2 : 3) || !Array.isArray(saved.overlays)) throw new Error("Unsupported settings");
    const candidates = saved.overlays;
    const overlays2 = candidates.map(normalizeOverlay).filter(Boolean);
    const notices = [];
    if (overlays2.length !== candidates.length) notices.push("Some invalid saved overlays were skipped.");
    const defaultSources = !migrating && Array.isArray(saved.defaultSources) && saved.defaultSources.every((key) => typeof key === "string") ? new Set(saved.defaultSources) : null;
    if (migrating) {
      notices.push("Saved selections migrated. Marker shape is now an explicit display setting.");
      notices.push(saveOverlays(storage2, overlays2));
    }
    return { overlays: overlays2, defaultSources, notice: notices.filter(Boolean).join(" ") };
  } catch {
    return { overlays: [], defaultSources: null, notice: "Saved overlays could not be loaded. You can still add overlays." };
  }
}
function saveOverlays(storage2, overlays2, defaultSources = null) {
  try {
    const saved = overlays2.map(normalizeOverlay);
    if (saved.some((overlay2) => !overlay2)) throw new Error("Invalid overlay settings");
    storage2.setItem(OVERLAY_STORAGE_KEY, JSON.stringify({
      version: 3,
      overlays: saved,
      ...defaultSources ? { defaultSources: [...defaultSources] } : {}
    }));
    return "";
  } catch {
    return "Overlay settings could not be saved. Changes apply only to this page session.";
  }
}

// development/web/src/client-osd.js
var canvas = document.getElementById("clientOsdCanvas");
var video4 = document.getElementById("video");
var toggleButton = document.getElementById("clientOsdControlsBtn");
var panel = document.getElementById("clientOsdControlsPanel");
var list = document.getElementById("overlayList");
var showExcluded = document.getElementById("showExcludedDetections");
var notice = document.getElementById("overlayNotice");
var connection = document.getElementById("overlayConnection");
var addButton = document.getElementById("addOverlayBtn");
var dialog2 = document.getElementById("overlayDialog");
var form = document.getElementById("overlayForm");
var featureSelect = document.getElementById("overlayFeature");
var outputSelect = document.getElementById("overlayOutput");
var sourceField = document.getElementById("overlaySourceField");
var sourceSummary = document.getElementById("overlaySourceSummary");
var editorDetails = document.getElementById("overlaySourceDetails");
var editorSettings = document.getElementById("overlayEditorSettings");
var editorHint = document.getElementById("overlayEditorHint");
var submitButton = document.getElementById("saveOverlayBtn");
var storage;
try {
  storage = window.localStorage;
} catch {
}
var restored = loadOverlays(storage);
var overlays = restored.overlays.filter((overlay2) => overlay2.featureId !== "inference-region");
notice.textContent = restored.notice;
var frameIndex = indexFrame(null);
var displayedFrameIndex = indexFrame(null);
var displayedFrameMatched = false;
var OVERLAY_HOLD_MS = 100;
var missingFrameSince = null;
var knownOutputs = /* @__PURE__ */ new Map();
var cardNodes = /* @__PURE__ */ new Map();
var expandedOverlays = /* @__PURE__ */ new Set();
var editing = null;
var draft = null;
var returnFocus = addButton;
var nextControlId = 0;
var editedRegion = null;
function setInferenceRegionEditing(identity) {
  if (identity?.producerId === editedRegion?.producerId && identity?.inferId === editedRegion?.inferId) return;
  editedRegion = identity ? { ...identity } : null;
  drawDisplayedFrame();
}
function getDisplayedFrameIndex() {
  return displayedFrameMatched ? displayedFrameIndex : null;
}
function node(tag, className, text3) {
  const result = document.createElement(tag);
  if (className) result.className = className;
  if (text3 !== void 0) result.textContent = text3;
  return result;
}
function persist() {
  notice.textContent = saveOverlays(storage, overlays, restored.defaultSources);
}
function setPanelOpen(open) {
  panel.hidden = !open;
  toggleButton.setAttribute("aria-expanded", String(open));
  toggleButton.setAttribute("aria-pressed", String(open));
  if (open) addButton.focus();
}
toggleButton.addEventListener("click", () => setPanelOpen(panel.hidden));
function styleControls(featureId, settings, changed, preview = changed, controls = featureFor(featureId)?.controls || []) {
  const container = node("div", "overlay-style-controls");
  for (const control of controls) {
    if (control.type === "checkbox") {
      const label2 = node("label", control.switch ? "model-toggle-switch overlay-visible" : "overlay-visibility");
      const input2 = document.createElement("input");
      input2.type = "checkbox";
      input2.checked = settings[control.key];
      if (control.ariaLabel) input2.setAttribute("aria-label", control.ariaLabel);
      input2.addEventListener("change", () => {
        settings[control.key] = input2.checked;
        changed();
      });
      if (control.switch) {
        input2.setAttribute("role", "switch");
        const track = node("span", "model-toggle-track");
        track.setAttribute("aria-hidden", "true");
        track.append(node("span", "model-toggle-thumb"));
        label2.append(input2, track);
      } else label2.append(input2, node("span", "wfr-txt-label", control.label));
      container.append(label2);
      continue;
    }
    const label = node("label", "overlay-field");
    label.append(node("span", "wfr-txt-label", control.label));
    if (control.type === "image") {
      const input2 = document.createElement("input");
      input2.type = "file";
      input2.accept = "image/png,image/jpeg,image/webp";
      input2.setAttribute("aria-label", control.label);
      const status3 = node("output", "overlay-hint wfr-txt-caption", settings[control.key] ? "Image saved in this browser." : "No image selected.");
      status3.setAttribute("role", "status");
      status3.id = `overlay-image-${++nextControlId}`;
      input2.setAttribute("aria-describedby", status3.id);
      const clear = node("button", "", "Clear image");
      clear.type = "button";
      let revision = 0;
      clear.addEventListener("click", () => {
        revision++;
        input2.value = "";
        input2.setCustomValidity("");
        input2.setAttribute("aria-invalid", "false");
        status3.setAttribute("data-state", "info");
        settings[control.key] = "";
        status3.textContent = "No image selected.";
        changed();
      });
      input2.addEventListener("change", async () => {
        const file = input2.files[0];
        if (!file) return;
        const current = ++revision;
        input2.setCustomValidity("Wait for the image to finish loading.");
        input2.setAttribute("aria-invalid", "false");
        status3.setAttribute("data-state", "info");
        status3.textContent = "Preparing image\u2026";
        try {
          const image = await loadLocalImage(file);
          if (current !== revision || !input2.isConnected) return;
          settings[control.key] = image;
          status3.textContent = "Image prepared locally; never uploaded.";
          changed();
        } catch (error2) {
          if (current === revision) {
            status3.textContent = error2.message;
            status3.setAttribute("data-state", "danger");
            input2.setAttribute("aria-invalid", "true");
          }
        } finally {
          if (current === revision) input2.setCustomValidity("");
        }
      });
      label.append(input2, status3);
      container.append(label, clear);
      continue;
    }
    if (control.type === "select") {
      const input2 = document.createElement("select");
      input2.setAttribute("aria-label", control.label);
      for (const option of control.options) input2.add(new Option(option.label, option.value));
      input2.value = settings[control.key];
      input2.addEventListener("change", () => {
        settings[control.key] = input2.value;
        changed();
      });
      label.append(input2);
      container.append(label);
      continue;
    }
    const row = node("span", "overlay-style-value");
    const input = document.createElement("input");
    input.type = control.type;
    input.setAttribute("aria-label", control.ariaLabel || control.label);
    for (const attribute of ["min", "max", "step"]) {
      if (control[attribute] !== void 0) input[attribute] = control[attribute];
    }
    input.value = settings[control.key];
    const value = node("output");
    const updateValue = () => {
      value.textContent = control.type === "range" ? `${Math.round(Number(input.value) * 100)}%` : input.value;
    };
    input.addEventListener("input", () => {
      settings[control.key] = control.type === "range" ? Number(input.value) : input.value;
      updateValue();
      preview();
    });
    input.addEventListener("change", changed);
    updateValue();
    row.append(input, value);
    label.append(row);
    container.append(label);
  }
  return container;
}
function technicalDetails(source) {
  const description = node("dl", "overlay-metadata wfr-txt-code--sm");
  for (const [label, value] of sourceDetails(source)) {
    description.append(node("dt", "", label), node("dd", "", value));
  }
  return description;
}
function selectionKey(overlay2) {
  return overlay2?.selection.primary ? sourceKey(overlay2.selection.primary) : "";
}
function updateSourceLabels() {
  const catalog = new Map(knownOutputs);
  for (const overlay2 of overlays) {
    if (overlay2.selection.primary) catalog.set(selectionKey(overlay2), overlay2.selection.primary);
  }
  for (const [overlay2, row] of cardNodes) {
    const sources = featureFor(overlay2.featureId)?.discover(catalog) || [];
    const labels = sourceLabels(overlay2.selection.primary ? [...sources, overlay2.selection.primary] : sources, false);
    const source = overlay2.selection.primary ? labels.get(selectionKey(overlay2)) : "No source selected";
    const title = `${row.featureLabel} \xB7 ${source}`;
    row.title.textContent = title;
    row.toggle.title = `${title}
${row.status.textContent}`;
    row.checkbox.setAttribute("aria-label", `Show ${title}`);
    row.remove.setAttribute("aria-label", `Remove ${title} overlay`);
    if (row.metadata.hidden && overlay2.selection.primary) {
      row.metadata.replaceChildren(node("summary", "", "Details"), technicalDetails(overlay2.selection.primary));
      row.metadata.hidden = false;
    }
  }
}
function renderList(editedOverlay = null) {
  for (const [overlay2, row] of cardNodes) {
    if (!overlays.includes(overlay2) || overlay2 === editedOverlay) {
      list.removeChild(row.card);
      cardNodes.delete(overlay2);
    }
  }
  if (!cardNodes.size) list.replaceChildren();
  if (!overlays.length) {
    list.append(node("p", "overlay-hint", "No overlays. Add an overlay to draw pipeline outputs on the video."));
  }
  for (const [index, overlay2] of overlays.entries()) {
    if (cardNodes.has(overlay2)) continue;
    const controlId = ++nextControlId;
    const card = node("article", "overlay-card");
    const header = node("div", "overlay-card-header");
    const featureLabel = featureFor(overlay2.featureId)?.label || overlay2.featureId;
    const visibility2 = node("label", "model-toggle-switch overlay-visible");
    const checkbox = document.createElement("input");
    checkbox.type = "checkbox";
    checkbox.setAttribute("role", "switch");
    checkbox.checked = overlay2.enabled;
    checkbox.addEventListener("change", () => {
      overlay2.enabled = checkbox.checked;
      if (!overlay2.enabled) featureFor(overlay2.featureId)?.release?.(overlay2);
      persist();
      updateStatuses();
      updateLegends();
    });
    const track = node("span", "model-toggle-track");
    track.setAttribute("aria-hidden", "true");
    track.append(node("span", "model-toggle-thumb"));
    visibility2.append(checkbox, track);
    const toggle = node("button", "overlay-toggle");
    toggle.type = "button";
    toggle.id = `overlay-toggle-${controlId}`;
    const chevron = node("span", "icon");
    chevron.setAttribute("data-icon", "chevron-right");
    chevron.setAttribute("aria-hidden", "true");
    const swatch = node("span", "overlay-swatch");
    swatch.setAttribute("aria-hidden", "true");
    swatch.hidden = !Object.hasOwn(overlay2.settings, "color");
    const title = node("span", "overlay-title wfr-txt-label");
    toggle.append(swatch, title, chevron);
    const status3 = node("p", "overlay-hint wfr-txt-caption");
    status3.id = `overlay-status-${controlId}`;
    const settings = node("div", "overlay-settings");
    settings.id = `overlay-settings-${controlId}`;
    settings.hidden = !expandedOverlays.has(overlay2);
    settings.setAttribute("role", "group");
    settings.setAttribute("aria-labelledby", toggle.id);
    toggle.setAttribute("aria-controls", settings.id);
    toggle.setAttribute("aria-describedby", status3.id);
    toggle.setAttribute("aria-expanded", String(!settings.hidden));
    toggle.addEventListener("click", () => {
      settings.hidden = !settings.hidden;
      toggle.setAttribute("aria-expanded", String(!settings.hidden));
      if (settings.hidden) expandedOverlays.delete(overlay2);
      else expandedOverlays.add(overlay2);
    });
    settings.append(status3, styleControls(
      overlay2.featureId,
      overlay2.settings,
      () => {
        persist();
        updateStatuses();
      },
      updateStatuses
    ));
    const legend = featureFor(overlay2.featureId)?.legend ? node("section", "overlay-legend") : null;
    if (legend) {
      legend.setAttribute("aria-label", "Class legend");
      settings.append(legend);
    }
    const actions = node("div", "overlay-actions");
    const edit = node("button", "", "Change source\u2026");
    edit.type = "button";
    edit.addEventListener("click", () => openEditor(overlay2, edit));
    const remove = node("button", "overlay-remove");
    remove.type = "button";
    remove.title = "Remove overlay";
    remove.setAttribute("aria-label", `Remove ${featureLabel} overlay`);
    const removeIcon = node("span", "icon");
    removeIcon.setAttribute("data-icon", "trash-2");
    removeIcon.setAttribute("aria-hidden", "true");
    remove.append(removeIcon);
    remove.addEventListener("click", () => {
      featureFor(overlay2.featureId)?.release?.(overlay2);
      expandedOverlays.delete(overlay2);
      overlays.splice(overlays.indexOf(overlay2), 1);
      persist();
      renderList();
      addButton.focus();
    });
    header.append(visibility2, toggle, remove);
    actions.append(edit);
    settings.append(actions);
    const metadata = node("details", "overlay-details");
    metadata.hidden = !overlay2.selection.primary;
    if (overlay2.selection.primary) metadata.append(node("summary", "", "Details"), technicalDetails(overlay2.selection.primary));
    settings.append(metadata);
    card.append(header, settings);
    cardNodes.set(overlay2, { card, toggle, title, checkbox, remove, status: status3, metadata, featureLabel, legend });
    const next = overlays.slice(index + 1).find((item) => cardNodes.has(item));
    list.insertBefore(card, cardNodes.get(next)?.card || null);
  }
  updateStatuses();
  updateSourceLabels();
  updateLegends();
}
function updateLegends() {
  for (const [overlay2, row] of cardNodes) {
    if (!row.legend) continue;
    const feature2 = featureFor(overlay2.featureId);
    const resolved = !displayedFrameIndex.frame ? { message: "Waiting for matching video metadata." } : resolveOverlay(displayedFrameIndex, overlay2, { displayedFrameMatched });
    const legend = feature2.legend(resolved, overlay2.settings);
    if (!row.legendNodes) {
      row.legendNodes = /* @__PURE__ */ new Map();
      row.legendMessage = node("p", "overlay-hint wfr-txt-caption");
      row.legendList = node("ul", "overlay-legend-list");
      const header = node("div", "overlay-legend-header");
      header.append(node("p", "wfr-txt-label", "Class legend"));
      if (feature2.classControls) {
        const reset = node("button", "wfr-txt-caption", "Reset labels");
        reset.type = "button";
        reset.addEventListener("click", () => {
          for (const style of Object.values(overlay2.settings.classes)) delete style.label;
          for (const item of row.legendNodes.values()) item.name.value = "";
          persist();
          updateLegends();
        });
        header.append(reset);
      }
      row.legend.replaceChildren(header, row.legendMessage, row.legendList);
      if (feature2.classControls) row.legend.append(node(
        "p",
        "overlay-hint wfr-txt-caption",
        "Class opacity is multiplied by the overlay opacity. Hidden classes reveal the video."
      ));
    }
    const message2 = overlay2.enabled ? legend.message : "Overlay hidden.";
    if (row.legendMessage.textContent !== message2) row.legendMessage.textContent = message2;
    const present = new Set(legend.entries.filter((entry) => entry.present).map((entry) => entry.id));
    for (const entry of legend.entries) {
      let item = row.legendNodes.get(entry.id);
      if (!item) {
        const swatch = feature2.classControls ? null : node("span", "overlay-swatch");
        swatch?.setAttribute("aria-hidden", "true");
        const element2 = node("li", "wfr-txt-caption");
        const heading = node("div", "overlay-class-heading");
        const presence = feature2.classControls ? null : node("span", "overlay-class-presence");
        const name = node(feature2.classControls ? "input" : "span", "overlay-class-name");
        if (feature2.classControls) heading.append(name);
        else heading.append(swatch, name, presence);
        element2.append(heading);
        if (feature2.classControls) {
          element2.className += " overlay-class-row";
          const settings = overlay2.settings.classes?.[entry.id] || { enabled: entry.enabled, color: entry.color, opacity: entry.opacity };
          const preview = () => {
            var _a;
            ((_a = overlay2.settings).classes ?? (_a.classes = {}))[entry.id] = settings;
            updateLegends();
          };
          name.type = "text";
          name.maxLength = 80;
          name.placeholder = `Class ${entry.id}`;
          name.value = settings.label || "";
          name.setAttribute("aria-label", `Class ${entry.id} name`);
          name.addEventListener("input", () => {
            const label = name.value.trim();
            if (label) settings.label = label;
            else delete settings.label;
            preview();
          });
          name.addEventListener("change", () => {
            name.value = settings.label || "";
            persist();
          });
          name.addEventListener("keydown", (event) => {
            if (event.key === "Enter") {
              event.preventDefault();
              name.blur();
            }
          });
          const controls = feature2.classControls.map((control) => ({
            ...control,
            ariaLabel: `Class ${entry.id} (${entry.id}) ${control.label.toLowerCase()}`
          }));
          const inputs2 = styleControls(overlay2.featureId, settings, () => {
            preview();
            persist();
          }, preview, controls);
          inputs2.className += " overlay-class-controls";
          element2.append(inputs2);
        } else name.textContent = entry.label;
        const nextId = [...row.legendNodes.keys()].sort((a, b) => a - b).find((id) => id > entry.id);
        row.legendList.insertBefore(element2, row.legendNodes.get(nextId)?.element || null);
        item = { element: element2, swatch, presence, heading, name, label: `${entry.id} \xB7 ${entry.label}` };
        row.legendNodes.set(entry.id, item);
      }
      item.label = `${entry.id} \xB7 ${entry.label}`;
      if (item.swatch && item.color !== entry.color) {
        item.swatch.style.setProperty("--overlay-color", entry.color);
        item.color = entry.color;
      }
    }
    for (const [id, item] of row.legendNodes) {
      const [presentLabel, absentLabel] = legend.presenceLabels || ["In frame", "Not in frame"];
      const text3 = present.has(id) ? presentLabel : resolved.state === "ready" ? absentLabel : "Unavailable";
      if (item.presence && item.presence.textContent !== text3) {
        item.presence.textContent = text3;
      }
      const title = `${item.label} \xB7 ${text3}`;
      if (item.heading.title !== title) {
        item.heading.title = title;
        if (feature2.classControls) item.name.setAttribute("aria-description", text3);
      }
    }
  }
}
function updateStatuses() {
  for (const [overlay2, row] of cardNodes) {
    row.checkbox.checked = overlay2.enabled;
    const index = featureFor(overlay2.featureId)?.requiresFreshMatch ? displayedFrameIndex : frameIndex;
    const resolved = resolveOverlay(index, overlay2, { displayedFrameMatched });
    const state2 = overlayStatus(index, overlay2, knownOutputs, resolved);
    if (row.status.textContent !== state2) row.status.textContent = state2;
    const available2 = !["waiting", "unsupported"].includes(resolved.state);
    const color = /^#[0-9a-f]{6}$/i.test(overlay2.settings.color) ? overlay2.settings.color : "transparent";
    if (row.color !== color || row.available !== available2) {
      row.card.style.setProperty("--overlay-color", color);
      row.card.setAttribute("data-unavailable", String(!available2));
      row.color = color;
      row.available = available2;
    }
    const tooltip = `${row.title.textContent}
${state2}`;
    if (row.toggle.title !== tooltip) row.toggle.title = tooltip;
  }
}
function availableDescriptors() {
  const descriptors = new Map(knownOutputs);
  if (editing?.selection.primary) descriptors.set(selectionKey(editing), editing.selection.primary);
  if (draft?.selection.primary) descriptors.set(selectionKey(draft), draft.selection.primary);
  return descriptors;
}
function refreshFeatures() {
  const previous = featureSelect.value;
  const catalog = availableDescriptors();
  const features = new Map(OVERLAY_FEATURES.filter((feature2) => feature2.id !== "inference-region" && (feature2.render || feature2.discover(catalog).length)).map((feature2) => [feature2.id, feature2.label]));
  for (const overlay2 of [editing, draft]) {
    if (overlay2 && !features.has(overlay2.featureId)) features.set(overlay2.featureId, featureFor(overlay2.featureId)?.label || overlay2.featureId);
  }
  featureSelect.replaceChildren();
  for (const [id, label] of features) featureSelect.add(new Option(label, id));
  if (!features.size) featureSelect.add(new Option("Waiting for pipeline outputs", ""));
  if (features.has(previous)) featureSelect.value = previous;
  featureSelect.disabled = !features.size;
}
function refreshOutputs(previous = outputSelect.value) {
  const catalog = availableDescriptors();
  const feature2 = featureFor(featureSelect.value);
  if (feature2?.requiresExplicitSource && draft && draft.featureId !== featureSelect.value) previous = "";
  const sources = feature2?.discover(catalog) || [];
  const choices = new Map(sources.map((source) => [sourceKey(source), source]));
  for (const overlay2 of [editing, draft]) {
    if (overlay2?.featureId === featureSelect.value && overlay2.selection.primary) choices.set(selectionKey(overlay2), overlay2.selection.primary);
  }
  const descriptors = [...choices.values()];
  const labels = sourceLabels(descriptors, false);
  outputSelect.replaceChildren();
  const hasChoice = descriptors.length > (feature2?.requiresExplicitSource ? 0 : 1);
  const waiting = draft?.featureId === featureSelect.value && !draft.selection.primary || !draft && editing?.featureId === featureSelect.value && !editing.selection.primary;
  if (hasChoice && (waiting || !choices.has(previous))) outputSelect.add(new Option("Choose a source", ""));
  for (const source of descriptors) {
    const key = sourceKey(source);
    outputSelect.add(new Option(labels.get(key), key));
  }
  if (choices.has(previous)) outputSelect.value = previous;
  sourceField.hidden = !hasChoice;
  outputSelect.disabled = !hasChoice;
  outputSelect.required = hasChoice;
  sourceSummary.hidden = hasChoice;
  sourceSummary.textContent = descriptors.length === 1 ? `From ${labels.get(sourceKey(descriptors[0]))}` : feature2?.requiresExplicitSource ? "Choose a source when available." : "Source will be selected when available.";
  updateDraft();
}
function updateDraft() {
  const source = availableDescriptors().get(outputSelect.value) || null;
  if (!featureSelect.value) {
    draft = null;
    editorSettings.replaceChildren();
    editorDetails.hidden = true;
    editorHint.textContent = "Choose what to show.";
    submitButton.disabled = true;
    return;
  }
  const key = source ? sourceKey(source) : "";
  if (!draft || draft.featureId !== featureSelect.value || selectionKey(draft) !== key) {
    const previousDraft = draft;
    draft = createOverlay(featureSelect.value, source);
    draft.enabled = editing?.enabled ?? true;
    if (previousDraft?.featureId === draft.featureId && !previousDraft.selection.primary) {
      draft.settings = previousDraft.settings;
    } else if (editing?.featureId === draft.featureId && selectionKey(editing) === key) {
      draft.settings = { ...editing.settings };
    }
    if (draft.settings !== previousDraft?.settings) {
      editorSettings.replaceChildren(styleControls(draft.featureId, draft.settings, updateDraft));
    }
    editorDetails.replaceChildren(node("summary", "", "Details"));
    if (source) editorDetails.append(technicalDetails(source));
  }
  editorDetails.hidden = !source;
  const index = featureFor(draft.featureId)?.requiresFreshMatch ? displayedFrameIndex : frameIndex;
  const resolved = resolveOverlay(index, draft, { displayedFrameMatched });
  const needsChoice = !source && !outputSelect.disabled;
  const hint = needsChoice ? "Choose a source." : resolved.state === "ready" ? "" : resolved.message;
  if (editorHint.textContent !== hint) editorHint.textContent = hint;
  submitButton.disabled = resolved.state === "unsupported" || needsChoice;
}
function openEditor(overlay2, opener) {
  editing = overlay2;
  draft = null;
  editorDetails.open = false;
  returnFocus = opener;
  document.getElementById("overlayDialogTitle").textContent = overlay2 ? "Edit overlay" : "Add overlay";
  submitButton.textContent = overlay2 ? "Apply" : "Add";
  refreshFeatures();
  if (overlay2) featureSelect.value = overlay2.featureId;
  refreshOutputs(selectionKey(overlay2));
  dialog2.showModal();
}
addButton.addEventListener("click", () => openEditor(null, addButton));
featureSelect.addEventListener("change", () => refreshOutputs());
outputSelect.addEventListener("change", updateDraft);
document.getElementById("cancelOverlayBtn").addEventListener("click", () => dialog2.close());
dialog2.addEventListener("close", () => {
  editing = null;
  draft = null;
  if (returnFocus.isConnected) returnFocus.focus();
  else addButton.focus();
});
form.addEventListener("submit", (event) => {
  event.preventDefault();
  if (!draft || submitButton.disabled) return;
  const index = featureFor(draft.featureId)?.requiresFreshMatch ? displayedFrameIndex : frameIndex;
  if (resolveOverlay(index, draft, { displayedFrameMatched }).state === "unsupported") return;
  if (editing) {
    if (editing.featureId !== draft.featureId || selectionKey(editing) !== selectionKey(draft))
      featureFor(editing.featureId)?.release?.(editing);
    Object.assign(editing, draft);
  } else overlays.push(draft);
  persist();
  renderList(editing);
  dialog2.close();
});
function updateMetadata(frame, decodeError, index = indexFrame(frame, showExcluded.checked)) {
  frameIndex = index;
  connection.textContent = decodeError ? `Metadata unavailable: ${decodeError}` : frame ? "" : "Waiting for pipeline outputs";
  let changed = false;
  if (decodeError) {
    knownOutputs.clear();
    changed = true;
  }
  for (const [key, output] of frameIndex.outputs) {
    if (!knownOutputs.has(key)) {
      knownOutputs.set(key, output.source);
      changed = true;
    }
  }
  const bound = bindPendingOverlays(overlays, knownOutputs);
  const previousCount = overlays.length;
  const defaultsChanged = changed && addDefaultOverlays(overlays, knownOutputs, restored.defaultSources);
  if (bound || defaultsChanged) persist();
  if (overlays.length !== previousCount) renderList();
  updateStatuses();
  if (changed || bound) updateSourceLabels();
  if (dialog2.open) {
    if (changed) {
      refreshFeatures();
      refreshOutputs();
    } else updateDraft();
  }
}
showExcluded.addEventListener("change", () => {
  frameIndex = indexFrame(frameIndex.frame, showExcluded.checked);
  displayedFrameIndex = indexFrame(displayedFrameIndex.frame, showExcluded.checked);
  updateStatuses();
  drawDisplayedFrame();
  updateLegends();
});
window.addEventListener("metadata-message", (event) => {
  updateMetadata(event.detail?.frame_results || null, event.detail?.decode_error);
});
window.addEventListener("video-frame-results", (event) => {
  if (typeof video4.requestVideoFrameCallback !== "function") {
    clearDisplayedFrame();
    return;
  }
  displayedFrameMatched = Boolean(event.detail);
  if (event.detail) {
    displayedFrameIndex = indexFrame(event.detail, showExcluded.checked);
    missingFrameSince = null;
    updateMetadata(event.detail, void 0, displayedFrameIndex);
  } else {
    if (displayedFrameIndex.frame && missingFrameSince === null) missingFrameSince = performance.now();
    updateStatuses();
    if (dialog2.open) updateDraft();
  }
  drawDisplayedFrame();
  updateLegends();
});
function clearDisplayedFrame() {
  displayedFrameIndex = indexFrame(null);
  displayedFrameMatched = false;
  missingFrameSince = null;
  renderOsd(canvas, video4, displayedFrameIndex, overlays);
  updateStatuses();
  updateLegends();
  if (dialog2.open) updateDraft();
}
video4.addEventListener("emptied", clearDisplayedFrame);
window.addEventListener("video-frame-reset", clearDisplayedFrame);
function resetSources(message2) {
  frameIndex = indexFrame(null);
  knownOutputs.clear();
  clearDisplayedFrame();
  connection.textContent = message2;
  updateStatuses();
  updateSourceLabels();
  if (dialog2.open) {
    refreshFeatures();
    refreshOutputs();
  }
}
window.addEventListener("metadata-connection", (event) => {
  if (!event.detail.connected) resetSources("Metadata disconnected. Waiting for pipeline outputs.");
});
window.addEventListener("pipeline-stopped", () => resetSources("Pipeline stopped. Play to discover outputs."));
function drawDisplayedFrame() {
  if (missingFrameSince !== null && performance.now() - missingFrameSince >= OVERLAY_HOLD_MS) {
    clearDisplayedFrame();
    return;
  }
  renderOsd(
    canvas,
    video4,
    displayedFrameIndex,
    [...inferenceRegionOverlays(displayedFrameIndex, editedRegion), ...overlays],
    { displayedFrameMatched }
  );
}
function renderFrame() {
  drawDisplayedFrame();
  window.requestAnimationFrame(renderFrame);
}
renderList();
if (typeof video4.requestVideoFrameCallback !== "function") {
  console.warn("Synchronized overlays require requestVideoFrameCallback; overlays are disabled.");
}
window.requestAnimationFrame(renderFrame);

// development/web/src/prompt-reference.js
function validateReferenceSize(width, height, capability) {
  if (!Number.isInteger(width) || !Number.isInteger(height) || width < 1 || height < 1 || width > capability.maxReferenceDimension || height > capability.maxReferenceDimension || width * height * 3 > capability.maxReferenceBytes || width * height * 3 > capability.maxSerializedBytes) {
    throw new Error(`Reference must fit ${capability.maxReferenceDimension} pixels per side and the target RGB byte limit. Use a lower-resolution video stream.`);
  }
}
function rgbaToRgb(rgba) {
  const pixels = new Uint8Array(rgba.length / 4 * 3);
  for (let source = 0, destination = 0; source < rgba.length; source += 4, destination += 3) {
    pixels[destination] = rgba[source];
    pixels[destination + 1] = rgba[source + 1];
    pixels[destination + 2] = rgba[source + 2];
  }
  return pixels;
}
function capturePromptReference(video6, capability, { document: document2 = globalThis.document } = {}) {
  if (video6.readyState < 2 || !video6.videoWidth || !video6.videoHeight) {
    throw new Error("Wait for a decoded video frame before taking a snapshot.");
  }
  validateReferenceSize(video6.videoWidth, video6.videoHeight, capability);
  const canvas3 = document2.createElement("canvas");
  canvas3.width = video6.videoWidth;
  canvas3.height = video6.videoHeight;
  const context = canvas3.getContext("2d", { colorSpace: "srgb", willReadFrequently: true });
  context.drawImage(video6, 0, 0);
  const rgba = context.getImageData(0, 0, canvas3.width, canvas3.height).data;
  return { width: canvas3.width, height: canvas3.height, pixels: rgbaToRgb(rgba), canvas: canvas3 };
}

// development/web/src/prompt-inputs.js
var MAX_UINT64 = (1n << 64n) - 1n;
function validPromptBox(box) {
  return box && ["left", "top", "right", "bottom"].every((key) => Number.isFinite(box[key])) && box.left >= 0 && box.left < box.right && box.right <= 1 && box.top >= 0 && box.top < box.bottom && box.bottom <= 1;
}
function promptPoint(x, y, width, height, videoWidth, videoHeight, clamp3 = false) {
  if (![x, y, width, height, videoWidth, videoHeight].every(Number.isFinite) || Math.min(width, height, videoWidth, videoHeight) <= 0) {
    return null;
  }
  const rect = calculateContainedRect(width, height, videoWidth, videoHeight);
  const point = { x: (x - rect.x) / rect.width, y: (y - rect.y) / rect.height };
  if (!clamp3 && (point.x < 0 || point.x > 1 || point.y < 0 || point.y > 1)) {
    return null;
  }
  return { x: Math.max(0, Math.min(1, point.x)), y: Math.max(0, Math.min(1, point.y)) };
}
function requestEnvelope(target2, requestId, revision) {
  if (typeof requestId !== "bigint" || typeof revision !== "bigint" || requestId <= 0n || requestId > MAX_UINT64 || revision <= 0n || revision > MAX_UINT64 || !target2?.inference_instance || !target2?.source_name) {
    throw new Error("A destination and nonzero uint64 request/revision are required.");
  }
  const destination = new RequestDestinationT(target2.inference_instance, target2.source_name);
  return new RequestEnvelopeT(requestId, revision, destination);
}
function encodeBoxPrompt(target2, requestId, revision, box) {
  const request3 = requestEnvelope(target2, requestId, revision);
  if (!validPromptBox(box)) {
    throw new Error("A valid box is required.");
  }
  const payload = new BoxPromptPayloadT(new PromptBoxT(box.left, box.top, box.right, box.bottom));
  const packet = new BoxPromptInputsT(1, 0, request3, payload);
  const builder = new Builder();
  const root2 = packet.pack(builder);
  BoxPromptInputs.finishBoxPromptInputsBuffer(builder, root2);
  return btoa(String.fromCharCode(...builder.asUint8Array()));
}
function textPromptGroups(text3, capability) {
  const descriptions = text3.split(/\r?\n/).map((line) => line.trim()).filter(Boolean);
  const encoder = new TextEncoder();
  if (!descriptions.length || descriptions.length > capability.maxGroups || descriptions.some((value) => value.includes("\0") || encoder.encode(value).length > capability.maxDescriptionBytes)) {
    throw new Error(`Enter 1\u2013${capability.maxGroups} categories, one per line (up to ${capability.maxDescriptionBytes} UTF-8 bytes each).`);
  }
  return descriptions.map((description, index) => new TextPromptGroupT(`group-${index + 1}`, description));
}
function encodeTextPrompt(target2, requestId, revision, text3, capability) {
  const request3 = requestEnvelope(target2, requestId, revision);
  const groups = textPromptGroups(text3, capability);
  const packet = new TextPromptInputsT(1, 0, request3, new TextPromptPayloadT(groups));
  const builder = new Builder();
  const root2 = packet.pack(builder);
  TextPromptInputs.finishTextPromptInputsBuffer(builder, root2);
  const bytes = builder.asUint8Array();
  if (bytes.length > capability.maxSerializedBytes) {
    throw new Error("Text prompt exceeds the target packet size limit.");
  }
  return btoa(Array.from(bytes, (byte) => String.fromCharCode(byte)).join(""));
}
function encodeVisualPrompt(target2, requestId, revision, { reference, box }, capability) {
  const request3 = requestEnvelope(target2, requestId, revision);
  if (!reference || !validPromptBox(box)) {
    throw new Error("A reference image and valid box are required.");
  }
  validateReferenceSize(reference.width, reference.height, capability);
  if (!(reference.pixels instanceof Uint8Array) || reference.pixels.length !== reference.width * reference.height * 3) {
    throw new Error("Reference pixels must be complete RGB8 data.");
  }
  const image = new PromptReferenceImageT(reference.width, reference.height, PromptReferenceEncoding.RGB8, reference.pixels);
  const region = new VisualPromptBoxT(box.left, box.top, box.right, box.bottom);
  const group = new VisualPromptGroupT("group-1", null, 0, region);
  const packet = new VisualPromptInputsT(1, 0, request3, new VisualPromptPayloadT([image], [group]));
  const builder = new Builder();
  const root2 = packet.pack(builder);
  VisualPromptInputs.finishVisualPromptInputsBuffer(builder, root2);
  const bytes = builder.asUint8Array();
  if (bytes.length > capability.maxSerializedBytes) {
    throw new Error("Visual prompt exceeds the target packet size limit.");
  }
  return bytes;
}
function matchingPromptResult(frame, target2, sessionId, request3) {
  if (!frame || !target2 || !sessionId || !request3) {
    return false;
  }
  for (const association of frame.layers || []) {
    if (association.payloadType !== "PromptAssociation" || association.inferElementId !== target2.infer_id) {
      continue;
    }
    for (const { data } of association.detections || []) {
      if (data.application !== 0 || data.sessionId !== sessionId || data.requestId !== String(request3.requestId) || data.revision !== String(request3.revision) || data.parentId === "0" || data.inferenceInstance !== target2.inference_instance || data.sourceName !== target2.source_name) {
        continue;
      }
      const producer = association.producer;
      if (!producer?.instanceId || !producer.component) {
        continue;
      }
      if (["TPRM", "VPRM"].includes(request3.format) && Array.isArray(data.matches) && data.matches.length === 0) {
        return true;
      }
      if ((frame.layers || []).some((layer2) => layer2.payloadType === "InstanceSegmentationMasks" && layer2.inferElementId === association.inferElementId && layer2.producer?.instanceId === producer.instanceId && layer2.producer?.component === producer.component && (layer2.detections || []).some((item) => item.type === "InstanceSegmentationMask" && item.data.parentUuid === data.parentId))) {
        return true;
      }
    }
  }
  return false;
}

// development/web/src/prompt-panel.js
var modes = [
  ["TPRM", "Text categories"],
  ["BPRM", "Within defined box"],
  ["VPRM", "Video snapshot"]
];
var edges = ["left", "top", "right", "bottom"];
var PromptPanel = class {
  constructor(target2, panels2) {
    this.target = target2;
    this.panels = panels2;
    this.node = document.getElementById("prompt-panel").content.firstElementChild.cloneNode(true);
    this.form = this.node.querySelector("form");
    this.fields = this.form.elements;
    this.sections = Object.fromEntries(Array.from(
      this.form.querySelectorAll("[data-section]"),
      (element2) => [element2.dataset.section, element2]
    ));
    this.blocked = "";
    this.drafts = {
      TPRM: "",
      BPRM: { left: 0.25, top: 0.25, right: 0.75, bottom: 0.75 },
      VPRM: { reference: null, box: null }
    };
    this.snapshotNumber = 0;
    this.updateFormats();
    this.fields.format.onchange = () => {
      this.panels.stopDrawing();
      this.showDraft();
      this.edited();
    };
    this.fields.categories.oninput = () => {
      this.drafts.TPRM = this.fields.categories.value;
      this.edited();
    };
    for (const key of edges) {
      this.fields[key].oninput = () => {
        const box = Object.fromEntries(edges.map((edge) => [edge, this.fields[edge].valueAsNumber]));
        this.setBox(box);
        this.edited();
      };
    }
    this.fields.capture.onclick = () => this.capture();
    this.fields.draw.onclick = () => this.panels.toggleDrawing(this);
    this.fields.clear.onclick = () => this.submit("cancel");
    this.form.onsubmit = (event) => {
      event.preventDefault();
      this.submit("submit");
    };
    this.node.ontoggle = () => this.panels.disclose(this);
    this.showDraft();
  }
  updateFormats() {
    const previous = this.mode;
    this.fields.format.replaceChildren();
    for (const [format, label] of modes) {
      if (this.capability(format)) {
        this.fields.format.add(new Option(label, format));
      }
    }
    if (this.capability(previous)) {
      this.fields.format.value = previous;
    }
  }
  capability(format) {
    return this.target.formats.find((item) => item.format === format && item.major === 1 && item.minor === 0);
  }
  get mode() {
    return this.fields.format.value;
  }
  get draft() {
    return this.drafts[this.mode];
  }
  get state() {
    return this.panels.session.state(this.target.target);
  }
  setBox(box) {
    if (this.mode === "VPRM") {
      this.drafts.VPRM = { ...this.draft, box };
    } else {
      this.drafts.BPRM = box;
    }
  }
  updateBox(box) {
    this.setBox(box);
    this.showDraft();
    this.edited();
  }
  edited() {
    this.state.message = "";
    this.panels.focus(this);
    this.render();
  }
  showDraft() {
    const box = this.mode === "BPRM" ? this.draft : this.drafts.VPRM.box;
    for (const edge of edges) {
      this.fields[edge].value = box?.[edge] ?? "";
    }
  }
  capture() {
    try {
      const reference = capturePromptReference(this.panels.video, this.capability("VPRM"));
      reference.number = ++this.snapshotNumber;
      this.drafts.VPRM = { reference, box: null };
      this.sections.reference.replaceChildren(reference.canvas);
      this.panels.stopDrawing();
      this.showDraft();
      this.edited();
    } catch (error2) {
      this.state.message = error2.message;
      this.render();
    }
  }
  draftError() {
    if (this.mode === "TPRM") {
      try {
        textPromptGroups(this.draft, this.capability("TPRM"));
      } catch (error2) {
        return error2.message;
      }
      return "";
    }
    if (this.mode === "VPRM" && !this.draft.reference) {
      return "Take a snapshot to select an example.";
    }
    const box = this.mode === "BPRM" ? this.draft : this.draft?.box;
    return validPromptBox(box) ? "" : "Enter or draw a box.";
  }
  submit(command) {
    if (command === "submit" ? this.fields.apply.disabled : this.fields.clear.disabled) {
      return;
    }
    try {
      this.panels.session.command(this.target.target, command, this.draft, this.mode);
    } catch (error2) {
      this.state.message = error2.message;
    }
    this.panels.refresh();
  }
  isApplied() {
    const { active, applied } = this.state;
    if (!active || active.format !== this.mode) {
      return false;
    }
    if (this.mode === "TPRM") {
      return this.draft === applied;
    }
    const visual = this.mode === "VPRM";
    if (visual && this.draft.reference?.number !== applied.snapshotNumber) {
      return false;
    }
    const draftBox = visual ? this.draft.box : this.draft;
    const appliedBox = visual ? applied.box : applied;
    return draftBox && edges.every((key) => draftBox[key] === appliedBox[key]);
  }
  render() {
    const { state: state2, fields: fields2, sections } = this;
    const text3 = this.mode === "TPRM";
    const visual = this.mode === "VPRM";
    const reference = this.drafts.VPRM.reference;
    const blocked = this.blocked || !this.target.route_supported && this.target.reason || !this.target.route_supported && "Display route unavailable." || !this.mode && "No supported prompt formats.";
    const error2 = this.draftError();
    const busy = this.panels.session.busy;
    const applied = this.isApplied();
    fields2.format.disabled = Boolean(blocked);
    sections.text.hidden = !text3;
    fields2.categories.disabled = Boolean(blocked);
    sections.coordinates.hidden = text3;
    for (const key of edges) {
      fields2[key].disabled = text3 || Boolean(blocked) || visual && !reference;
    }
    sections.draw.hidden = text3;
    fields2.capture.hidden = !visual;
    fields2.capture.disabled = Boolean(blocked || globalThis.OPK_FEED_PAUSED) || this.panels.video.readyState < 2;
    fields2.draw.disabled = Boolean(blocked) || (visual ? !reference : !this.panels.liveAvailable());
    fields2.draw.setAttribute("aria-pressed", String(this.panels.drawing === this));
    sections.reference.hidden = !visual || !reference;
    fields2.apply.disabled = Boolean(blocked || error2) || busy || applied;
    fields2.clear.disabled = busy || !state2.active;
    let status3 = applied ? "Changes applied." : "Changes not applied yet.";
    if (blocked) {
      status3 = blocked;
    } else if (state2.pending) {
      status3 += " Waiting for acknowledgement.";
    } else if (state2.message || error2) {
      status3 += " " + (state2.message || error2);
    }
    if (state2.active) {
      status3 += ` Active revision ${state2.active.revision}`;
      if (state2.active.format === "VPRM") {
        status3 += `, snapshot ${state2.applied.snapshotNumber}`;
      }
      status3 += state2.observed ? " observed on a frame." : " awaiting a frame.";
    }
    if (sections.status.textContent !== status3) {
      sections.status.textContent = status3;
    }
    this.panels.paint(this);
  }
};

// development/web/src/prompt-session.js
function matchesIdentity(message2, request3) {
  return request3 && message2.request_id === String(request3.requestId) && message2.revision === String(request3.revision);
}
var PromptSession = class {
  constructor(send) {
    this.send = send;
    this.disconnect();
  }
  disconnect() {
    this.sessionId = "";
    this.targets = [];
    this.states = /* @__PURE__ */ new Map();
    this.nextRequestId = 1n;
    this.nextCommandId = 1n;
  }
  capabilities(message2) {
    if (message2.version !== 1 || typeof message2.session_id !== "string" || !message2.session_id || !Array.isArray(message2.targets)) {
      return false;
    }
    if (this.sessionId !== message2.session_id) {
      this.disconnect();
    }
    this.sessionId = message2.session_id;
    this.updateTargets(message2.targets);
    return true;
  }
  updateTargets(targets) {
    const previous = this.targets;
    this.targets = targets.filter((target2) => target2 && typeof target2.target === "string" && Array.isArray(target2.formats) && typeof target2.inference_instance === "string" && typeof target2.source_name === "string" && typeof target2.destination_element === "string");
    for (const target2 of previous) {
      const next = this.targets.find((candidate) => candidate.target === target2.target);
      if (!next || ["target_binding", "destination_element", "source_name", "inference_instance", "infer_id"].some((key) => target2[key] !== next[key])) {
        this.states.delete(target2.target);
      }
    }
  }
  get busy() {
    return Array.from(this.states.values()).some((state2) => state2.pending);
  }
  state(name) {
    if (!this.states.has(name)) {
      this.states.set(name, { active: null, pending: null, message: "" });
    }
    return this.states.get(name);
  }
  command(name, command, value, format = "BPRM") {
    const target2 = this.targets.find((item) => item.target === name);
    const state2 = this.state(name);
    if (!this.sessionId || !target2 || this.busy) {
      return false;
    }
    if (command === "submit" && !target2.route_supported) {
      return false;
    }
    const commandId = `ui-${this.nextCommandId++}`;
    const wire = {
      type: "prompt_command",
      version: 1,
      session_id: this.sessionId,
      command_id: commandId,
      target: name,
      target_binding: target2.target_binding,
      command
    };
    let request3 = state2.active;
    if (command === "submit") {
      request3 = state2.active ? { requestId: state2.active.requestId, revision: state2.active.revision + 1n, format } : { requestId: this.nextRequestId++, revision: 1n, format };
      const capability = target2.formats.find((item) => item.format === format && item.major === 1 && item.minor === 0);
      if (!capability) {
        return false;
      }
      if (format === "VPRM") {
        wire.binaryPayload = encodeVisualPrompt(target2, request3.requestId, request3.revision, value, capability);
      } else {
        wire.payload_b64 = format === "TPRM" ? encodeTextPrompt(target2, request3.requestId, request3.revision, value, capability) : encodeBoxPrompt(target2, request3.requestId, request3.revision, value);
      }
    } else if (command === "cancel") {
      if (!request3) {
        return false;
      }
      wire.request_id = String(request3.requestId);
      wire.revision = String(request3.revision);
    } else {
      return false;
    }
    const submitted = command === "submit" && format === "VPRM" ? { snapshotNumber: value.reference.number, box: value.box } : value;
    state2.pending = { commandId, command, request: request3, value: submitted };
    if (!this.send(wire)) {
      state2.pending = null;
      state2.message = "Unable to send. Check the control connection and try again.";
      return false;
    }
    state2.message = "Awaiting ingress reply.";
    return true;
  }
  receive(message2) {
    if (message2.version !== 1 || message2.session_id && message2.session_id !== this.sessionId) {
      return false;
    }
    const state2 = this.states.get(message2.target);
    if (!state2) {
      return false;
    }
    const pending2 = state2.pending;
    if (message2.type === "prompt_failure") {
      if (message2.session_id !== this.sessionId) {
        return false;
      }
      const failure = `Invocation failed: ${message2.reason || "Unknown failure"}`;
      if (pending2?.command === "submit" && matchesIdentity(message2, pending2.request)) {
        pending2.failure = failure;
      } else if (matchesIdentity(message2, state2.active)) {
        state2.message = failure;
      } else {
        return false;
      }
      return true;
    }
    if (!pending2 || message2.command_id !== pending2.commandId) {
      return false;
    }
    if (message2.type === "prompt_error") {
      state2.pending = null;
      state2.message = `Command not dispatched: ${message2.reason || "Unknown transport error"}`;
      return true;
    }
    if (message2.type !== "prompt_ack" || message2.session_id !== this.sessionId || message2.command !== pending2.command || typeof message2.accepted !== "boolean") {
      return false;
    }
    const identityMatches = matchesIdentity(message2, pending2.request);
    if (message2.accepted && !identityMatches && !(message2.basis === "event-return" && message2.request_id === "0" && message2.revision === "0")) {
      return false;
    }
    state2.pending = null;
    if (message2.accepted) {
      state2.active = pending2.command === "submit" ? pending2.request : null;
      state2.applied = pending2.command === "submit" ? pending2.value : null;
      state2.observed = Boolean(pending2.observed);
      state2.message = pending2.command === "cancel" ? "Prompt cleared." : pending2.failure || "";
    } else {
      state2.message = `Ingress rejected command: ${message2.reason || "No reason supplied"}`;
    }
    return true;
  }
};

// development/web/src/prompt-panels.js
function showBox(surface, applied, box, area) {
  const selector = applied ? ".prompt-box.applied" : ".prompt-box.draft";
  let outline = surface.querySelector(selector);
  if (!validPromptBox(box)) {
    outline?.remove();
    return;
  }
  if (!outline) {
    outline = document.createElement("div");
    outline.className = applied ? "prompt-box applied" : "prompt-box draft";
    surface.append(outline);
  }
  Object.assign(outline.style, {
    left: `${area.x + box.left * area.width}px`,
    top: `${area.y + box.top * area.height}px`,
    width: `${(box.right - box.left) * area.width}px`,
    height: `${(box.bottom - box.top) * area.height}px`
  });
}
var PromptPanels = class {
  constructor(send, repaintCards) {
    this.session = new PromptSession(send);
    this.repaintCards = repaintCards;
    this.panels = /* @__PURE__ */ new Map();
    this.generation = 0;
    this.video = document.getElementById("video");
    this.live = document.getElementById("prompt-live-surface");
    this.bindDrawing(this.live);
    this.observer = new ResizeObserver(() => this.refresh());
    this.observer.observe(this.live.parentElement);
    for (const type of ["resize", "loadeddata", "emptied"]) {
      this.video.addEventListener(type, () => this.refresh());
    }
    window.addEventListener("feed-pause-change", () => this.refresh());
    window.addEventListener("video-layout-change", () => this.refresh());
    window.addEventListener("roi-editor-visibility-change", () => this.refresh());
    window.addEventListener("video-frame-results", ({ detail }) => this.observe(detail));
    document.addEventListener("keydown", (event) => {
      if (event.key === "Escape") {
        this.stopDrawing();
        this.refresh();
      }
    });
  }
  inventory(targets, configurationId) {
    this.configurationId = configurationId;
    this.session.updateTargets(targets);
    this.reconcile();
  }
  reconcile() {
    for (const [name, panel3] of this.panels) {
      if (panel3.stateOwner !== this.session.states.get(name)) {
        this.drop(panel3);
      } else {
        const target2 = this.session.targets.find((candidate) => candidate.target === name);
        if (JSON.stringify(panel3.target) !== JSON.stringify(target2)) {
          panel3.target = target2;
          panel3.updateFormats();
          panel3.showDraft();
        }
      }
    }
    const signature = JSON.stringify([this.session.sessionId, this.configurationId, this.session.targets]);
    if (signature !== this.signature) {
      this.signature = signature;
      ++this.generation;
    }
  }
  receive(message2) {
    if (message2.type === "prompt_capabilities") {
      if (this.session.capabilities(message2)) {
        this.reconcile();
        this.repaintCards();
      }
    } else if (this.session.receive(message2)) {
      this.refresh();
    }
  }
  disconnect() {
    this.session.disconnect();
    this.reconcile();
  }
  drop(panel3) {
    if (this.drawing === panel3) {
      this.stopDrawing();
    }
    if (this.focused === panel3) {
      this.focused = null;
      this.live.hidden = true;
    }
    this.observer.unobserve(panel3.sections.reference);
    this.panels.delete(panel3.target.target);
    panel3.node.remove();
  }
  mount(card, model, reason) {
    const targets = this.session.targets.filter((target3) => target3.destination_element === model.element_name);
    if (!this.session.sessionId || !targets.length) {
      return;
    }
    const target2 = targets.length === 1 ? targets[0] : targets.find((candidate) => {
      const owner = this.session.states.get(candidate.target);
      return owner?.active || owner?.pending;
    });
    if (!target2) {
      const warning = document.createElement("p");
      warning.className = "prompt-panel wfr-txt-caption";
      warning.textContent = "Model Prompting unavailable. Multiple prompt routes target this model.";
      card.append(warning);
      return;
    }
    let panel3 = this.panels.get(target2.target);
    if (!panel3) {
      panel3 = new PromptPanel(target2, this);
      panel3.stateOwner = panel3.state;
      this.panels.set(target2.target, panel3);
      this.bindDrawing(panel3.sections.reference);
      this.observer.observe(panel3.sections.reference);
    }
    panel3.node.querySelector("summary").setAttribute("aria-label", `Model Prompting for ${model.displayName || model.name} (${model.element_name})`);
    panel3.blocked = reason || !model.active && "Activate this model to use prompts.";
    card.append(panel3.node);
    panel3.render();
  }
  refresh() {
    if (this.drawing && (this.drawing.blocked || !this.drawing.node.open || !this.drawing.node.isConnected || this.drawing.mode === "BPRM" && !this.liveAvailable())) {
      this.stopDrawing();
    }
    for (const panel3 of this.panels.values()) {
      panel3.render();
    }
  }
  observe(frame) {
    for (const panel3 of this.panels.values()) {
      const state2 = panel3.state;
      const pending2 = state2.pending;
      if (pending2?.command === "submit" && !pending2.observed && matchingPromptResult(frame, panel3.target, this.session.sessionId, pending2.request)) {
        pending2.observed = true;
      }
      if (!state2.observed && matchingPromptResult(frame, panel3.target, this.session.sessionId, state2.active)) {
        state2.observed = true;
        panel3.render();
      }
    }
  }
  focus(panel3) {
    if (this.focused !== panel3 && this.drawing) {
      const previous = this.drawing;
      this.stopDrawing();
      previous.fields.draw.setAttribute("aria-pressed", "false");
    }
    this.focused = panel3;
  }
  disclose(panel3) {
    if (panel3.node.open) {
      this.focus(panel3);
    } else if (this.focused === panel3) {
      this.stopDrawing();
      this.focused = null;
      this.live.hidden = true;
    }
    this.refresh();
  }
  liveAvailable() {
    if (document.getElementById("roiEditEnabled")?.checked) return false;
    if (!this.video.videoWidth || !this.video.videoHeight || document.body.matches(".video-feed-hidden, .is-feed-paused")) {
      return false;
    }
    const style = getComputedStyle(this.video);
    if (style.objectPosition !== "50% 50%" || style.objectFit !== "contain") {
      return false;
    }
    for (let element2 = this.video; element2; element2 = element2.parentElement) {
      const css = getComputedStyle(element2);
      if (css.transform !== "none" || css.rotate && css.rotate !== "none" || css.scale && !["1", "none"].includes(css.scale) || css.translate && css.translate !== "none" || css.zoom && !["1", "normal"].includes(css.zoom)) {
        return false;
      }
    }
    return true;
  }
  paint(panel3) {
    const visual = panel3.mode === "VPRM";
    const reference = panel3.drafts.VPRM.reference;
    if (this.focused === panel3) {
      this.live.hidden = !panel3.node.open || !panel3.node.isConnected || panel3.blocked || !panel3.target.route_supported || panel3.mode !== "BPRM" || !this.liveAvailable();
    }
    const surface = visual ? panel3.sections.reference : this.live;
    if (surface.hidden || (visual ? !reference : this.focused !== panel3)) {
      return;
    }
    const rect = calculateContainedRect(
      surface.clientWidth,
      surface.clientHeight,
      visual ? reference.width : this.video.videoWidth,
      visual ? reference.height : this.video.videoHeight
    );
    const { applied, active } = panel3.state;
    const sameSource = active?.format === panel3.mode && (!visual || reference?.number === applied.snapshotNumber);
    const accepted = sameSource ? visual ? applied.box : applied : null;
    showBox(surface, true, accepted, rect);
    const draft2 = visual ? panel3.draft.box : panel3.draft;
    showBox(surface, false, panel3.isApplied() ? null : draft2, rect);
  }
  stopDrawing() {
    if (this.pointer && this.surface.hasPointerCapture(this.pointer.id)) {
      this.surface.releasePointerCapture(this.pointer.id);
    }
    this.pointer = null;
    this.surface?.classList.remove("is-drawing");
    this.drawing = null;
  }
  toggleDrawing(panel3) {
    const wasDrawing = this.drawing === panel3;
    this.stopDrawing();
    this.focus(panel3);
    if (!wasDrawing) {
      this.drawing = panel3;
      this.surface = panel3.mode === "VPRM" ? panel3.sections.reference : this.live;
      this.surface.classList.add("is-drawing");
    }
    this.refresh();
  }
  bindDrawing(surface) {
    const point = (event, clamp3) => {
      const rect = surface.getBoundingClientRect();
      const reference = this.drawing.mode === "VPRM" ? this.drawing.draft.reference : null;
      return promptPoint(
        event.clientX - rect.left,
        event.clientY - rect.top,
        rect.width,
        rect.height,
        reference?.width || this.video.videoWidth,
        reference?.height || this.video.videoHeight,
        clamp3
      );
    };
    surface.onpointerdown = (event) => {
      if (!this.drawing || this.surface !== surface || this.pointer || event.button !== 0) {
        return;
      }
      const start = point(event, false);
      if (start) {
        event.preventDefault();
        surface.setPointerCapture(event.pointerId);
        this.pointer = { id: event.pointerId, start };
      }
    };
    surface.onpointermove = (event) => {
      if (!this.pointer || this.surface !== surface || this.pointer.id !== event.pointerId) {
        return;
      }
      const end = point(event, true);
      if (end) {
        const { start } = this.pointer;
        this.drawing.updateBox({
          left: Math.min(start.x, end.x),
          top: Math.min(start.y, end.y),
          right: Math.max(start.x, end.x),
          bottom: Math.max(start.y, end.y)
        });
      }
    };
    surface.onpointerup = surface.onpointercancel = surface.onlostpointercapture = (event) => {
      if (this.surface === surface && this.pointer?.id === event.pointerId) {
        this.stopDrawing();
        this.refresh();
      }
    };
  }
};

// development/web/src/roi-editor-state.js
function displayedRegion(index, port2) {
  if (!index || !port2?.source?.available) return null;
  const identity = port2.outputIdentity;
  const outputs2 = (index.byPayload.get("InferenceRegion") || []).filter((output) => output.source.producerComponent === "gstreamer/opkinfer" && output.source.producerInstanceId === identity?.producerId && output.source.inferElementId === identity?.inferId);
  if (outputs2.length !== 1) return null;
  const source = outputs2[0].source;
  const resolved = resolveOverlay(index, { featureId: "inference-region", selection: { primary: source }, settings: {} }, { displayedFrameMatched: true });
  if (resolved.state !== "ready" || resolved.items.length !== 1) return null;
  const region = resolved.items[0].data;
  return region.frameWidth === port2.source.width && region.frameHeight === port2.source.height ? region : null;
}
function portStatus(port2, pipeline2, connected) {
  const supported = Boolean(connected && port2?.supported === true && port2.version === INPUT_VERSION && validTarget(port2.target) && Number.isSafeInteger(port2.configurationId) && port2.configurationId >= 0);
  const stopped = !pipeline2 || ["READY", "NULL"].includes(pipeline2.state) || pipeline2.pending === "READY";
  const reason = !connected ? "Control disconnected. Waiting for fresh state." : !supported ? "ROI input is unavailable for this stage." : stopped ? "Waiting for video. Start the pipeline to edit ROI." : pipeline2.pending ? "Pipeline is changing state." : !["PAUSED", "PLAYING"].includes(pipeline2.state) || !port2.source?.available || !validSourceSize(port2.source) ? "Waiting for negotiated video dimensions." : "";
  return { supported, stopped, reason };
}
function editableRegions(index, models2, pipeline2, connected) {
  const ports = models2.flatMap((model) => model.inputPorts || []).filter((port2) => validTarget(port2?.target));
  const targets = /* @__PURE__ */ new Map(), identities = /* @__PURE__ */ new Map();
  const identityKey = (port2) => JSON.stringify([port2.outputIdentity?.producerId, port2.outputIdentity?.inferId]);
  for (const port2 of ports) {
    const target2 = targetKey(port2.target), identity = identityKey(port2);
    targets.set(target2, (targets.get(target2) || 0) + 1);
    identities.set(identity, (identities.get(identity) || 0) + 1);
  }
  return ports.flatMap((port2) => {
    if (targets.get(targetKey(port2.target)) !== 1 || identities.get(identityKey(port2)) !== 1 || portStatus(port2, pipeline2, connected).reason) return [];
    const region = displayedRegion(index, port2);
    return region ? [{ port: port2, region }] : [];
  });
}
var RoiEditorState = class {
  constructor() {
    this.revision = 0;
    this.editRevision = 0;
    this.close();
  }
  invalidate() {
    this.revision++;
    this.editRevision++;
    this.known = false;
    this.draft = void 0;
    this.confirmed = void 0;
    this.dirty = false;
    this.pending = false;
  }
  close() {
    this.invalidate();
    this.target = null;
    this.port = null;
    this.basis = "";
  }
  open(target2) {
    this.close();
    this.target = structuredClone(target2);
  }
  observe(models2, pipeline2, connected) {
    const ports = models2.flatMap((model) => model.inputPorts || []).filter((port3) => targetKey(port3.target) === targetKey(this.target));
    const port2 = ports.length === 1 ? ports[0] : null;
    const { supported, stopped, reason } = portStatus(port2, pipeline2, connected);
    const basis = JSON.stringify([
      supported,
      stopped,
      port2?.configurationId,
      port2?.source?.available,
      port2?.source?.width,
      port2?.source?.height,
      port2?.outputIdentity?.producerId,
      port2?.outputIdentity?.inferId
    ]);
    const changed = basis !== this.basis;
    if (changed) this.invalidate();
    this.basis = basis;
    this.port = port2;
    this.canRead = supported;
    this.reason = reason;
    return changed;
  }
  accept(result, revision, editRevision = this.editRevision) {
    if (revision !== this.revision || result.configurationId !== this.port?.configurationId || targetKey(result.target) !== targetKey(this.target)) return false;
    if (result.source.available !== this.port.source?.available || result.source.available && (result.source.width !== this.port.source.width || result.source.height !== this.port.source.height) || result.outputIdentity.producerId !== this.port.outputIdentity?.producerId || result.outputIdentity.inferId !== this.port.outputIdentity?.inferId) return false;
    this.known = true;
    this.confirmed = structuredClone(result.value);
    if (editRevision === this.editRevision) this.restore();
    else this.dirty = roiKey(this.draft) !== roiKey(this.currentValue);
    return true;
  }
  get currentValue() {
    const pixels = this.port?.source?.available ? roiPixels(this.confirmed, this.port.source) : null;
    return this.confirmed === null ? null : pixels ? { ...pixels, units: "pixels" } : void 0;
  }
  restore() {
    this.draft = this.currentValue;
    this.dirty = false;
    this.editRevision++;
  }
  edit(value) {
    this.draft = value;
    this.dirty = this.pending || roiKey(value) !== roiKey(this.currentValue);
    this.editRevision++;
  }
  get pixels() {
    return this.known && this.port?.source?.available ? roiPixels(this.draft, this.port.source) : null;
  }
  get editable() {
    return this.canRead && this.known && !this.reason;
  }
  get errors() {
    return roiErrors(this.draft, this.port?.source?.available ? this.port.source : null);
  }
  get canCommit() {
    return this.editable && !this.pending && this.dirty && !Object.keys(this.errors).length;
  }
  get reportDiffers() {
    return this.known && roiKey(this.port?.value) !== roiKey(this.confirmed);
  }
  request(operation) {
    if (operation === "set" && !this.canCommit) throw new Error("ROI is not ready to update.");
    return {
      operation,
      target: structuredClone(this.target),
      configurationId: this.port.configurationId,
      ...operation === "set" ? {
        value: structuredClone(this.draft),
        ...this.draft === null ? {} : { expectedSource: { width: this.port.source.width, height: this.port.source.height } }
      } : {}
    };
  }
};

// development/web/src/roi-editor.js
var element = (id) => document.getElementById(id);
var panel2 = element("roiEditor");
var canvas2 = element("roiEditCanvas");
var video5 = element("video");
var parking = element("roiEditorParking");
var editToggle = element("roiEditEnabled");
var picker = element("roiPicker");
var state = new RoiEditorState();
var fields = Object.fromEntries(ROI_FIELDS.map((key) => [key, element(`roi${key[0].toUpperCase()}${key.slice(1)}`)]));
var models = [];
var pipeline = null;
var host = null;
var ticket = null;
var attemptedRevision = -1;
var gesture = null;
var error = "";
var hoverMode = "outside";
var queued = false;
var refreshNeeded = false;
var repainting = false;
var pendingPointer = null;
var pointerTarget = null;
var pickerSnapshot = null;
var animationFrame = null;
var unknownOutcomes = /* @__PURE__ */ new Map();
var requestKey = (input) => JSON.stringify([targetKey(input.target), input.configurationId]);
function retireUnknownOutcomes() {
  if (!pipeline || !roiInputsAvailable() || !unknownOutcomes.size) return;
  const current = new Set(models.flatMap((model) => model.inputPorts || []).map(requestKey));
  for (const key of unknownOutcomes.keys()) if (!current.has(key)) unknownOutcomes.delete(key);
}
function markOutcomeUnknown(input, message2 = "Request no longer tracked. Read current state before making further changes.") {
  unknownOutcomes.set(requestKey(input), `Outcome unknown for ${JSON.stringify(input.target.elementPath)} (configuration ${input.configurationId}). ${message2}`);
  retireUnknownOutcomes();
}
function text2(node2, value) {
  if (node2.textContent !== value) node2.textContent = value;
}
function writeFields() {
  const value = state.pixels;
  for (const key of ROI_FIELDS) fields[key].value = value?.[key] ?? "";
}
function updateUi() {
  if (!state.target) return;
  element("roiFields").disabled = !editToggle.checked || !state.editable;
  element("roiReset").disabled = !editToggle.checked || !state.editable;
  element("roiRead").disabled = !state.canRead || state.pending;
  element("roiRead").hidden = state.known || state.pending || !state.canRead;
  const source = state.port?.source;
  text2(element("roiSource"), source?.available ? `${source.width} \xD7 ${source.height} px` : "Source size unavailable");
  const errors = state.dirty ? state.errors : {};
  for (const key of ROI_FIELDS) {
    const detail = errors[key] || "";
    fields[key].setCustomValidity(detail);
    fields[key].setAttribute("aria-invalid", String(Boolean(detail)));
    fields[key].step = "1";
    fields[key].min = "0";
    fields[key].max = source?.[key === "x" || key === "width" ? "width" : "height"] ?? "";
    text2(element(`${fields[key].id}Error`), detail);
  }
  text2(element("roiStatus"), state.pending ? ticket?.operation === "set" ? "Updating\u2026" : "Loading\u2026" : state.reason || "");
  text2(element("roiReportNotice"), refreshNeeded && state.dirty ? "Settings changed in another client." : "");
  const message2 = [state.port && unknownOutcomes.get(requestKey(state.port)), error].filter(Boolean).join(" ");
  text2(element("roiError"), message2);
  element("roiError").hidden = !message2;
}
function refreshIfIdle() {
  if (host?.open && refreshNeeded && !state.dirty && !gesture && !pendingPointer && !pickerSnapshot && !state.pending && state.canRead) void request2("get");
}
function cancelGesture(restore = true) {
  const waiting = pendingPointer;
  pendingPointer = null;
  if (waiting && canvas2.hasPointerCapture(waiting.pointerId)) canvas2.releasePointerCapture(waiting.pointerId);
  if (gesture) {
    const previous = gesture;
    gesture = null;
    if (canvas2.hasPointerCapture(previous.pointerId)) canvas2.releasePointerCapture(previous.pointerId);
    if (restore) {
      state.edit(previous.before);
      writeFields();
      updateUi();
    }
  }
  queueMicrotask(refreshIfIdle);
}
function abandonRequest() {
  const previous = ticket;
  ticket = null;
  if (previous?.operation === "set") markOutcomeUnknown(previous.input);
  previous?.controller.abort();
}
function observe() {
  if (!state.target || !host?.open) return;
  const previousValue = roiKey(state.port?.value);
  if (state.observe(models, pipeline, roiInputsAvailable())) {
    cancelGesture(false);
    pointerTarget = null;
    hidePicker();
    abandonRequest();
    queued = refreshNeeded = false;
    error = "";
    writeFields();
  } else if (previousValue !== roiKey(state.port?.value) && state.reportDiffers) refreshNeeded = true;
  updateUi();
  if (state.canRead && !state.known && !ticket && attemptedRevision !== state.revision) void request2("get");
  else refreshIfIdle();
}
function commit() {
  if (!state.dirty) {
    refreshIfIdle();
    return;
  }
  if (!editToggle.checked || repainting || !state.editable || Object.keys(state.errors).length) return;
  queued = true;
  if (!state.pending) void request2("set");
}
async function request2(operation, keepError = false) {
  if (!state.canRead || state.pending || operation === "set" && (!editToggle.checked || !state.canCommit)) return;
  if (operation === "get") refreshNeeded = false;
  cancelGesture(operation !== "set");
  const input = state.request(operation);
  const current = { controller: new AbortController(), input, operation, revision: state.revision, editRevision: state.editRevision };
  let recover = false;
  if (operation === "set") queued = false;
  ticket = current;
  attemptedRevision = state.revision;
  state.pending = true;
  if (!keepError) error = "";
  updateUi();
  try {
    const result = await requestPipelineInput(input, { signal: current.controller.signal });
    if (ticket !== current || !state.target) return;
    const edited = current.editRevision !== state.editRevision;
    if (!state.accept(result, current.revision, current.editRevision)) {
      state.invalidate();
      attemptedRevision = state.revision;
      writeFields();
      throw new Error("Source changed during readback. Retry after fresh state arrives.");
    }
    if (operation === "get") unknownOutcomes.delete(requestKey(input));
    if (!edited) writeFields();
  } catch (failure) {
    if (ticket !== current || !state.target) return;
    if (failure.outcomeUnknown) markOutcomeUnknown(input, failure.message);
    error = failure.outcomeUnknown ? "" : failure.message;
    cancelGesture(false);
    pointerTarget = null;
    hidePicker();
    queued = refreshNeeded = false;
    state.invalidate();
    attemptedRevision = state.revision;
    writeFields();
    recover = operation === "set";
  } finally {
    if (ticket === current) {
      ticket = null;
      state.pending = false;
      updateUi();
      armPendingGesture();
      if (recover && state.canRead) void request2("get", true);
      else if (queued && state.canCommit) void request2("set");
      else refreshIfIdle();
    }
  }
}
function closeEditor() {
  if (host) host.open = false;
  host = null;
  cancelGesture(false);
  abandonRequest();
  state.close();
  queued = refreshNeeded = false;
  pointerTarget = null;
  hidePicker();
  panel2.hidden = true;
  parking.append(panel2);
  setInferenceRegionEditing(null);
  canvas2.width = canvas2.height = 1;
  window.dispatchEvent(new Event("roi-editor-visibility-change"));
}
function openEditor2(detail) {
  const nextHost = detail?.host;
  if (!nextHost?.open || !nextHost.isConnected) {
    if (host === nextHost) closeEditor();
    return;
  }
  if (host === nextHost) return;
  if (!validTarget(detail.target)) return;
  if (host && host !== nextHost) host.open = false;
  cancelGesture(false);
  abandonRequest();
  state.open(detail.target);
  queued = refreshNeeded = false;
  host = nextHost;
  error = "";
  pointerTarget = null;
  hidePicker();
  panel2.setAttribute("aria-label", `Region of interest for ${detail.label}`);
  host.append(panel2);
  panel2.hidden = false;
  observe();
  window.dispatchEvent(new Event("roi-editor-visibility-change"));
}
window.addEventListener("roi-editor-toggle", (event) => openEditor2(event.detail));
window.addEventListener("roi-panels-change", (event) => {
  repainting = event.detail.repainting;
  if (!repainting && host && !host.isConnected) closeEditor();
});
window.addEventListener("pipeline-state-change", (event) => {
  pipeline = event.detail;
  if (!pipeline) observe();
});
window.addEventListener("models-change", (event) => {
  models = event.detail || [];
  retireUnknownOutcomes();
  observe();
});
window.addEventListener("pipeline-stopped", () => {
  hidePicker();
  cancelGesture(false);
  pointerTarget = null;
  if (!state.target) return;
  queued = refreshNeeded = false;
  state.invalidate();
  abandonRequest();
  writeFields();
  updateUi();
});
document.addEventListener("keydown", (event) => {
  if (event.key !== "Escape" || event.defaultPrevented || event.isComposing || document.querySelector("dialog[open]")) return;
  if (picker.matches(":popover-open")) {
    event.preventDefault();
    hidePicker();
    (host?.querySelector("summary") || editToggle).focus({ preventScroll: true });
  } else if (host?.open) {
    event.preventDefault();
    const summary = host.querySelector("summary");
    closeEditor();
    summary?.focus();
  } else if (pendingPointer) {
    event.preventDefault();
    cancelGesture();
  }
});
element("roiForm").addEventListener("submit", (event) => {
  event.preventDefault();
  commit();
});
element("roiRead").addEventListener("click", () => {
  cancelGesture();
  queued = false;
  state.restore();
  void request2("get");
});
for (const field of Object.values(fields)) {
  field.addEventListener("input", () => {
    if (!editToggle.checked || !state.editable) return;
    cancelGesture(false);
    state.edit({ ...Object.fromEntries(ROI_FIELDS.map((key) => [key, fields[key].valueAsNumber])), units: "pixels" });
    queued = false;
    error = "";
    updateUi();
    refreshIfIdle();
  });
  field.addEventListener("change", commit);
  field.addEventListener("keydown", (event) => {
    if (event.key === "Enter") {
      event.preventDefault();
      commit();
    }
  });
}
element("roiReset").addEventListener("click", () => {
  if (!editToggle.checked || !state.editable) return;
  cancelGesture(false);
  state.edit(null);
  error = "";
  writeFields();
  updateUi();
  commit();
});
editToggle.addEventListener("change", () => {
  hidePicker();
  cancelGesture(false);
  pointerTarget = null;
  queued = refreshNeeded = false;
  if (state.target) {
    abandonRequest();
    state.invalidate();
    writeFields();
    observe();
  }
  if (animationFrame !== null) window.cancelAnimationFrame(animationFrame);
  drawEditor();
  window.dispatchEvent(new Event("roi-editor-visibility-change"));
});
function pointerGeometry() {
  if (!editToggle.checked || document.body.classList.contains("video-feed-hidden") || document.querySelector("dialog[open]") || video5.readyState < 2 || element("videoFreezeFrame")?.classList.contains("is-visible")) return null;
  const reference = element("clientOsdCanvas");
  const draftStyle = getComputedStyle(canvas2);
  if (draftStyle.display === "none" || draftStyle.opacity === "0" || draftStyle.transform !== "none" || [draftStyle.scale, draftStyle.rotate, draftStyle.translate, draftStyle.perspective].some((value) => value && value !== "none")) return null;
  let mirrorX = false;
  for (const node2 of [video5, reference, ...ancestors(reference.parentElement)]) {
    const style2 = getComputedStyle(node2);
    if (style2.display === "none" || style2.visibility === "hidden" || style2.opacity === "0" || [style2.scale, style2.rotate, style2.translate, style2.perspective].some((value) => value && value !== "none")) return null;
    if (style2.transform !== "none") {
      if (node2 === video5 || node2 === reference) return null;
      const matrix = new DOMMatrixReadOnly(style2.transform);
      if (!matrix.is2D || ![1, -1].includes(matrix.a) || matrix.b !== 0 || matrix.c !== 0 || matrix.d !== 1) return null;
      if (matrix.a === -1) mirrorX = !mirrorX;
    }
  }
  const style = getComputedStyle(video5);
  if (style.objectFit !== "contain" || style.objectPosition !== "50% 50%") return null;
  const bounds = reference.getBoundingClientRect(), videoBounds = video5.getBoundingClientRect();
  if (!bounds.width || !bounds.height || ["left", "top", "width", "height"].some((key) => Math.abs(bounds[key] - videoBounds[key]) > 1)) return null;
  if (!canvas2.hidden) {
    const draftBounds = canvas2.getBoundingClientRect();
    if (["left", "top", "width", "height"].some((key) => Math.abs(bounds[key] - draftBounds[key]) > 1)) return null;
  }
  const mapper = createCoordinateMapper({
    canvasWidth: reference.clientWidth,
    canvasHeight: reference.clientHeight,
    videoWidth: video5.videoWidth,
    videoHeight: video5.videoHeight,
    perception: null
  });
  return {
    bounds,
    mirrorX,
    mapper,
    width: reference.clientWidth,
    height: reference.clientHeight,
    layoutKey: JSON.stringify([
      bounds.left,
      bounds.top,
      bounds.width,
      bounds.height,
      reference.clientWidth,
      reference.clientHeight,
      video5.videoWidth,
      video5.videoHeight,
      mirrorX
    ])
  };
}
function* ancestors(node2) {
  for (; node2; node2 = node2.parentElement) yield node2;
}
function pointer(event, geometry, port2 = state.port) {
  return pointerPosition(
    event.clientX,
    event.clientY,
    geometry.bounds,
    geometry.width,
    geometry.height,
    video5.videoWidth,
    video5.videoHeight,
    port2.source,
    geometry.mirrorX
  );
}
function regionsFor(geometry) {
  return editableRegions(getDisplayedFrameIndex(), models, pipeline, roiInputsAvailable()).map(({ port: port2, region }) => {
    const key = targetKey(port2.target);
    const rect = key === targetKey(state.target) && state.pixels ? state.pixels : region;
    return { key, port: port2, rect, box: geometry.mapper.rect({ ...rect, frameWidth: port2.source.width, frameHeight: port2.source.height }) };
  });
}
function regionSignature(regions) {
  return JSON.stringify(regions.map(({ key, port: port2, rect }) => [
    key,
    port2.configurationId,
    port2.outputIdentity.producerId,
    port2.outputIdentity.inferId,
    port2.source.width,
    port2.source.height,
    ...ROI_FIELDS.map((field) => rect[field])
  ]).sort((a, b) => a[0].localeCompare(b[0])));
}
function regionsAt(event, geometry, regions) {
  return regions.filter((region) => {
    const point = pointer(event, geometry, region.port);
    return point?.inside && hitRegion(point, region.box) !== "outside";
  });
}
function selectRoi(region) {
  if (!editToggle.checked) return false;
  const path = JSON.stringify(region.port.target.elementPath);
  const summary = [...document.querySelectorAll(".model-roi-summary")].find((node2) => node2.dataset.roiTarget === path);
  if (!summary?.isConnected) return false;
  const nextHost = summary.parentElement;
  nextHost.open = true;
  openEditor2({ host: nextHost, target: region.port.target, label: roiStageLabel(region.port.outputIdentity) });
  if (!state.known && !state.pending && state.canRead) void request2("get");
  return host === nextHost;
}
function hidePicker() {
  const previous = pickerSnapshot;
  pickerSnapshot = null;
  if (picker.matches(":popover-open")) picker.hidePopover();
  if (previous) queueMicrotask(refreshIfIdle);
}
picker.addEventListener("toggle", () => {
  if (!picker.matches(":popover-open")) {
    pickerSnapshot = null;
    refreshIfIdle();
  }
});
document.addEventListener("pointerdown", (event) => {
  if (picker.matches(":popover-open") && !picker.contains(event.target)) hidePicker();
});
function showPicker(event, geometry, regions) {
  const choices = regionsAt(event, geometry, regions);
  if (!choices.length) return;
  hidePicker();
  const signature = regionSignature(regions), layoutKey = geometry.layoutKey;
  pickerSnapshot = { signature, layoutKey };
  picker.replaceChildren();
  for (const [index, region] of choices.entries()) {
    const button2 = document.createElement("button");
    button2.type = "button";
    button2.setAttribute("role", "menuitem");
    button2.tabIndex = index === 0 ? 0 : -1;
    button2.title = JSON.stringify(region.port.target.elementPath);
    button2.style.setProperty("--roi-color", roiColor(region.port.outputIdentity));
    const swatch = document.createElement("span");
    swatch.className = "roi-swatch";
    swatch.setAttribute("aria-hidden", "true");
    const label = document.createElement("span");
    label.textContent = roiStageLabel(region.port.outputIdentity);
    button2.append(swatch, label);
    button2.addEventListener("click", () => {
      const currentGeometry = pointerGeometry();
      const current = currentGeometry ? regionsFor(currentGeometry) : [];
      hidePicker();
      if (currentGeometry?.layoutKey !== layoutKey || regionSignature(current) !== signature) return;
      const selected = current.find((item) => item.key === region.key);
      if (selected && selectRoi(selected)) {
        pointerTarget = selected.key;
        host.querySelector("summary").focus({ preventScroll: true });
      }
    });
    picker.append(button2);
  }
  picker.style.left = picker.style.top = "0px";
  picker.showPopover();
  const bounds = picker.getBoundingClientRect(), gap = parseFloat(getComputedStyle(picker).paddingLeft);
  picker.style.left = `${Math.max(gap, Math.min(event.clientX, window.innerWidth - bounds.width - gap))}px`;
  picker.style.top = `${Math.max(gap, Math.min(event.clientY, window.innerHeight - bounds.height - gap))}px`;
  picker.querySelector("button").focus();
}
picker.addEventListener("keydown", (event) => {
  const buttons = [...picker.querySelectorAll("button")];
  if (["ArrowDown", "ArrowUp", "Home", "End"].includes(event.key)) {
    event.preventDefault();
    const index = buttons.indexOf(document.activeElement);
    const next = event.key === "Home" ? 0 : event.key === "End" ? buttons.length - 1 : (index + (event.key === "ArrowDown" ? 1 : -1) + buttons.length) % buttons.length;
    buttons.forEach((button2, at) => {
      button2.tabIndex = at === next ? 0 : -1;
    });
    buttons[next]?.focus();
  }
});
function updateGesture(event, geometry) {
  const end = pointer(event, geometry);
  if (!end) {
    cancelGesture();
    return;
  }
  const rect = dragRegion(gesture.mode, gesture.start, end, gesture.base, state.port.source);
  if (roiKey({ ...rect, units: "pixels" }) === roiKey({ ...state.pixels, units: "pixels" })) return;
  state.edit({ ...rect, units: "pixels" });
  queued = false;
  error = "";
  writeFields();
  updateUi();
}
function armPendingGesture() {
  if (pendingPointer?.kind !== "drag" || !state.editable) return;
  const waiting = pendingPointer;
  const geometry = pointerGeometry();
  const region = geometry && regionsFor(geometry).find((item) => item.key === waiting.key);
  if (!region || state.revision !== waiting.revision || geometry.layoutKey !== waiting.layoutKey || !state.pixels) {
    cancelGesture(false);
    return;
  }
  const start = pointer(waiting.start, geometry);
  const mode = start?.inside ? hitRegion(start, region.box) : "outside";
  if (mode === "outside") {
    cancelGesture(false);
    return;
  }
  pendingPointer = null;
  gesture = {
    pointerId: waiting.pointerId,
    start,
    base: state.pixels,
    mode,
    before: structuredClone(state.draft),
    revision: state.revision,
    layoutKey: geometry.layoutKey
  };
  updateGesture(waiting.last, geometry);
}
canvas2.addEventListener("pointerdown", (event) => {
  if (event.button !== 0 || event.isPrimary === false || gesture || pendingPointer) return;
  const geometry = pointerGeometry();
  if (!geometry) return;
  const regions = regionsFor(geometry), hits = regionsAt(event, geometry, regions);
  if (!hits.length) {
    pointerTarget = null;
    return;
  }
  event.preventDefault();
  const selected = hits.length === 1 ? hits[0] : hits.find((item) => item.key === pointerTarget);
  const start = { clientX: event.clientX, clientY: event.clientY };
  if (!selected) {
    pendingPointer = {
      kind: "choose",
      pointerId: event.pointerId,
      start,
      signature: regionSignature(regions),
      layoutKey: geometry.layoutKey
    };
  } else {
    hidePicker();
    if (!selectRoi(selected)) return;
    if (state.known && Object.keys(state.errors).length) {
      state.restore();
      writeFields();
      updateUi();
    }
    pendingPointer = {
      kind: "drag",
      pointerId: event.pointerId,
      start,
      last: start,
      key: selected.key,
      revision: state.revision,
      layoutKey: geometry.layoutKey
    };
    pointerTarget = selected.key;
  }
  canvas2.setPointerCapture(event.pointerId);
  armPendingGesture();
});
canvas2.addEventListener("pointermove", (event) => {
  const geometry = pointerGeometry();
  if (pendingPointer) {
    if (pendingPointer.pointerId === event.pointerId) pendingPointer.last = { clientX: event.clientX, clientY: event.clientY };
    return;
  }
  if (!gesture) {
    const hits = geometry ? regionsAt(event, geometry, regionsFor(geometry)) : [];
    const selected = hits.length === 1 ? hits[0] : hits.find((item) => item.key === pointerTarget);
    hoverMode = selected ? hitRegion(pointer(event, geometry, selected.port), selected.box) : hits.length ? "choose" : "outside";
    return;
  }
  if (gesture.pointerId !== event.pointerId) return;
  if (!geometry || gesture.revision !== state.revision || gesture.layoutKey !== geometry.layoutKey) {
    cancelGesture();
    return;
  }
  updateGesture(event, geometry);
});
canvas2.addEventListener("pointerup", (event) => {
  if (pendingPointer?.pointerId === event.pointerId) {
    const waiting = pendingPointer, geometry2 = pointerGeometry();
    cancelGesture(false);
    const regions = geometry2 ? regionsFor(geometry2) : [];
    if (waiting.kind === "choose" && geometry2?.layoutKey === waiting.layoutKey && regionSignature(regions) === waiting.signature)
      showPicker(waiting.start, geometry2, regions);
    return;
  }
  if (!gesture || gesture.pointerId !== event.pointerId) return;
  const geometry = pointerGeometry();
  if (!geometry || gesture.revision !== state.revision || geometry.layoutKey !== gesture.layoutKey || !regionsFor(geometry).some((region) => region.key === targetKey(state.target))) {
    cancelGesture();
    return;
  }
  cancelGesture(false);
  commit();
});
for (const type of ["pointercancel", "lostpointercapture"]) canvas2.addEventListener(type, (event) => {
  if (gesture && event.pointerId === gesture.pointerId || pendingPointer && event.pointerId === pendingPointer.pointerId) cancelGesture();
});
canvas2.addEventListener("contextmenu", (event) => {
  const geometry = pointerGeometry();
  if (!geometry) return;
  event.preventDefault();
  cancelGesture();
  showPicker(event, geometry, regionsFor(geometry));
});
function drawEditor() {
  animationFrame = null;
  if (canvas2.hidden !== !editToggle.checked) canvas2.hidden = !editToggle.checked;
  if (!editToggle.checked) {
    canvas2.style.visibility = "hidden";
    canvas2.style.pointerEvents = "none";
    setInferenceRegionEditing(null);
    return;
  }
  const geometry = pointerGeometry(), regions = geometry ? regionsFor(geometry) : [];
  const visible = Boolean(geometry && regions.length);
  if (gesture && (!visible || geometry.layoutKey !== gesture.layoutKey || !regions.some((region) => region.key === targetKey(state.target)))) cancelGesture();
  if (pendingPointer && (!visible || geometry.layoutKey !== pendingPointer.layoutKey)) cancelGesture(false);
  if (pickerSnapshot && (!visible || geometry.layoutKey !== pickerSnapshot.layoutKey || regionSignature(regions) !== pickerSnapshot.signature)) hidePicker();
  canvas2.style.visibility = visible ? "visible" : "hidden";
  canvas2.style.pointerEvents = visible ? "auto" : "none";
  const selected = regions.find((region) => region.key === targetKey(state.target) && state.pixels && host?.open);
  setInferenceRegionEditing(selected ? selected.port.outputIdentity : null);
  if (visible) {
    const mode = gesture?.mode || hoverMode;
    canvas2.style.cursor = ["nw", "se"].includes(mode) ? geometry?.mirrorX ? "nesw-resize" : "nwse-resize" : ["ne", "sw"].includes(mode) ? geometry?.mirrorX ? "nwse-resize" : "nesw-resize" : ["n", "s"].includes(mode) ? "ns-resize" : ["e", "w"].includes(mode) ? "ew-resize" : mode === "move" ? "move" : mode === "choose" ? "pointer" : "default";
    const dpr = window.devicePixelRatio || 1;
    const width = Math.max(1, Math.round(canvas2.clientWidth * dpr)), height = Math.max(1, Math.round(canvas2.clientHeight * dpr));
    if (canvas2.width !== width || canvas2.height !== height) {
      canvas2.width = width;
      canvas2.height = height;
    }
    const ctx = canvas2.getContext("2d");
    ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
    ctx.clearRect(0, 0, canvas2.clientWidth, canvas2.clientHeight);
    for (const region of regions) {
      const { box } = region;
      const display = geometry.mapper.display;
      ctx.save();
      ctx.beginPath();
      ctx.rect(display.x, display.y, display.width, display.height);
      ctx.clip();
      if (region === selected) {
        ctx.strokeStyle = "#000000";
        ctx.lineWidth = 4;
        ctx.strokeRect(box.x, box.y, box.width, box.height);
        const color = roiColor(region.port.outputIdentity);
        ctx.strokeStyle = color;
        ctx.lineWidth = 2;
        ctx.strokeRect(box.x, box.y, box.width, box.height);
        const kind = state.dirty || state.pending ? "Updating ROI" : state.draft === null ? "Full frame" : "ROI";
        drawTextChip(ctx, `${roiStageLabel(region.port.outputIdentity)} \xB7 ${kind}`, box.x + 8, box.y + 8, 13, color);
      }
      for (const handle of regionHandles(box)) {
        ctx.fillStyle = "#ffffff";
        ctx.fillRect(handle.x - 4, handle.y - 4, 8, 8);
        ctx.strokeStyle = "#000000";
        ctx.lineWidth = 1;
        ctx.strokeRect(handle.x - 4, handle.y - 4, 8, 8);
      }
      ctx.restore();
    }
  }
  animationFrame = window.requestAnimationFrame(drawEditor);
}
drawEditor();

// development/web/src/app.js
modelsManager.promptPanels = new PromptPanels(ctrlSendPrompt, () => modelsManager.repaint());
