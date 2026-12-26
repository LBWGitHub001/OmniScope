(function () {
  var es = null;
  var pkt = 0;
  var lastPkt = 0;
  var status = {};
  var doneSent = false;
  var iid = new URLSearchParams(location.search).get("i") || "";
  var expTimer = null;
  var expSynced = false;
  var modelSynced = false;

  function api(path) {
    if (!iid) return path;
    if (path.indexOf("/api/") === 0) return "/api/i/" + iid + path.slice(4);
    return "/api/i/" + iid + path;
  }

  var $ = function (id) { return document.getElementById(id); };

  function setExpLabel(us) {
    $("exp-val").textContent = Math.round(Number(us)) + " us";
  }

  function postCalib(body) {
    return fetch(api("/api/calib"), {
      method: "POST",
      headers: { "Content-Type": "application/json" },
      body: JSON.stringify(body),
    }).catch(function () {});
  }

  function sendExposure(us) {
    postCalib({ cmd: "set_exposure", exposure_us: Number(us) });
  }

  function setBar(idFill, idVal, v) {
    var pct = Math.max(0, Math.min(1, Number(v) || 0));
    var fill = $(idFill);
    fill.style.width = (pct * 100).toFixed(0) + "%";
    fill.classList.toggle("ready", pct >= 1);
    $(idVal).textContent = (pct * 100).toFixed(0) + "%";
  }

  function drawMap(samples, outlierIndices) {
    var c = $("map");
    var ctx = c.getContext("2d");
    var w = c.width, h = c.height;
    ctx.fillStyle = "#111217";
    ctx.fillRect(0, 0, w, h);
    ctx.strokeStyle = "#2c3038";
    ctx.strokeRect(0.5, 0.5, w - 1, h - 1);
    ctx.beginPath();
    ctx.moveTo(w / 2, 0); ctx.lineTo(w / 2, h);
    ctx.moveTo(0, h / 2); ctx.lineTo(w, h / 2);
    ctx.stroke();

    ctx.fillStyle = "rgba(204, 204, 220, 0.4)";
    ctx.font = "11px ui-monospace, SFMono-Regular, Menlo, Consolas, monospace";
    ctx.fillText("coverage XY", 8, 14);

    var outliers = {};
    (outlierIndices || []).forEach(function (idx) { outliers[idx] = true; });

    (samples || []).forEach(function (s, idx) {
      var x = 4 + Math.max(0, Math.min(1, s.x || 0)) * (w - 8);
      var y = 4 + Math.max(0, Math.min(1, s.y || 0)) * (h - 8);
      var r = Math.max(3, (s.size || 0.1) * 26);
      var col = outliers[idx] ? "#f07178" : "#5e6ad2";
      ctx.strokeStyle = col;
      ctx.beginPath();
      ctx.arc(x, y, r, 0, Math.PI * 2);
      ctx.stroke();
      ctx.fillStyle = col;
      ctx.beginPath();
      ctx.arc(x, y, 2, 0, Math.PI * 2);
      ctx.fill();
    });
  }

  function fmtVec(v, cols, digits) {
    if (!v || !v.length) return "";
    var d = digits == null ? 6 : digits;
    var lines = [];
    for (var i = 0; i < v.length; i += cols) {
      lines.push(v.slice(i, i + cols).map(function (x) {
        return Number(x).toFixed(d);
      }).join(", "));
    }
    return lines.join("\n");
  }

  function renderResultDetail(s) {
    if (!s.has_cam) {
      $("result-detail").textContent = "";
      return;
    }
    var detail = [];
    if (s.distortion_model) detail.push("model: " + s.distortion_model + (s.release_object ? " (RO)" : ""));
    if (s.calibrated_at) detail.push("calibrated_at: " + s.calibrated_at);
    var rms = s.rms_error != null && s.rms_error >= 0 ? s.rms_error : s.reproj;
    if (rms != null && rms >= 0) detail.push("RMS: " + Number(rms).toFixed(4) + " px");
    if (s.mean_error != null && s.mean_error >= 0) detail.push("Mean: " + Number(s.mean_error).toFixed(4) + " px");
    if (s.max_error != null && s.max_error >= 0) detail.push("Max: " + Number(s.max_error).toFixed(4) + " px");
    if (s.linear_error != null && s.linear_error >= 0) detail.push("Linear: " + Number(s.linear_error).toFixed(4) + " px");
    if (s.inlier_count != null) {
      detail.push("inliers: " + s.inlier_count + " / outliers: " + (s.outlier_count || 0));
    }
    detail.push("saved: " + (s.saved ? "yes" : "no"));
    if (s.result_path) detail.push("result: " + s.result_path);
    if (s.ros2_path) detail.push("ost.yaml: " + s.ros2_path);
    if (s.camera_matrix) {
      detail.push("K:");
      detail.push(fmtVec(s.camera_matrix, 3, 4));
    }
    if (s.distort_coeffs) {
      detail.push("D:");
      detail.push(fmtVec(s.distort_coeffs, 5, 6));
    }
    if (s.projection_matrix) {
      detail.push("P:");
      detail.push(fmtVec(s.projection_matrix, 4, 3));
    }
    if (s.std_dev_intrinsics && s.std_dev_intrinsics.length) {
      var names = ["fx", "fy", "cx", "cy", "k1", "k2", "p1", "p2", "k3", "k4", "k5", "k6"];
      var parts = [];
      for (var i = 0; i < Math.min(s.std_dev_intrinsics.length, names.length); i++) {
        var v = Number(s.std_dev_intrinsics[i]);
        if (v > 0) parts.push(names[i] + "±" + v.toFixed(i < 4 ? 3 : 5));
      }
      if (parts.length) detail.push("σ: " + parts.join(" "));
    }
    $("result-detail").textContent = detail.join("\n");
  }

  function showClosed(s) {
    renderResultDetail(s);
    $("hint").textContent = s.hint || "session closed";
    document.querySelectorAll(".btns button").forEach(function (b) { b.disabled = true; });
    var exp = $("exp");
    if (exp) exp.disabled = true;

    if (doneSent) return;
    doneSent = true;
    fetch(api("/api/done"), { method: "POST" }).catch(function () {});
  }

  function applyStatus(s) {
    status = s || {};
    var board = $("board");
    if (status.board) {
      board.textContent = "BOARD OK";
      board.className = "pill ok";
    } else if (status.undistort) {
      board.textContent = "UNDISTORT ON";
      board.className = "pill ok";
    } else {
      board.textContent = "BOARD --";
      board.className = "pill dead";
    }

    var qtxt = "";
    if (status.quadrants && status.quadrants.length === 4) {
      qtxt = " · Q[" + status.quadrants.join(",") + "]";
    }
    $("counts").textContent = "samples " + (status.n || 0) + qtxt;
    setBar("bx", "vx", status.x);
    setBar("by", "vy", status.y);
    setBar("bs", "vs", status.size);
    setBar("bk", "vk", status.skew);
    drawMap(status.samples, status.outlier_indices);

    var cov = $("cov");
    if (status.goodenough) {
      cov.textContent = "coverage READY";
      cov.className = "ready";
    } else if ((status.n || 0) >= (status.min_n || 20)) {
      cov.textContent = "coverage low, still ok";
      cov.className = "okish";
    } else {
      cov.textContent = "need more poses (min " + (status.min_n || 20) + ")";
      cov.className = "muted";
    }

    var res = [];
    if (status.has_cam) {
      var rms = status.rms_error != null && status.rms_error >= 0 ? status.rms_error : status.reproj;
      res.push("RMS " + Number(rms).toFixed(4) + " px");
      if (status.linear_error != null && status.linear_error >= 0) {
        res.push("lin " + Number(status.linear_error).toFixed(4) + " px");
      }
      if (status.saved) res.push("SAVED");
    }
    if (status.calibrated_at) res.push(status.calibrated_at);
    $("result").textContent = res.join(" · ");
    renderResultDetail(status);
    $("hint").textContent = status.hint || "";

    if (status.calib_done) {
      showClosed(status);
      return;
    }

    var minN = status.min_n || 20;
    $("btn-c").disabled = (status.n || 0) < minN;
    $("btn-d").disabled = !(status.n > 0);
    $("btn-do").disabled = !(status.outlier_count > 0);
    $("btn-u").disabled = !status.has_cam;
    $("btn-u").classList.toggle("active", !!status.undistort);
    $("btn-s").disabled = !status.has_cam;
    $("btn-r").disabled = !(status.n > 0 || status.has_cam);

    var exp = $("exp");
    if (exp) {
      exp.disabled = false;
      if (status.exposure_us != null && !expSynced) {
        expSynced = true;
        exp.value = String(status.exposure_us);
        setExpLabel(status.exposure_us);
      }
    }

    if (!modelSynced && status.distortion_model) {
      modelSynced = true;
      var mval = status.distortion_model === "equidistant" ? "fisheye" : status.distortion_model;
      $("model-sel").value = mval;
      $("chk-ro").checked = !!status.release_object;
    }
  }

  function showImage(b64, meta) {
    if (!b64) return;
    if (meta && meta.name && meta.name !== "calibrate") return;
    var img = $("frame");
    img.src = "data:image/jpeg;base64," + b64;
    img.style.display = "block";
    $("placeholder").style.display = "none";
  }

  function onEvent(ev) {
    var msg;
    try { msg = JSON.parse(ev.data); } catch (e) { return; }
    pkt++;
    if (msg.type === "state") {
      var sel = $("sender-sel");
      var cur = sel.value;
      sel.innerHTML = "";
      (msg.senders || []).forEach(function (n) {
        var o = document.createElement("option");
        o.value = n; o.textContent = n;
        if (n === (msg.active_sender || cur)) o.selected = true;
        sel.appendChild(o);
      });
      $("dot").className = "dot" + ((msg.senders || []).length ? "" : " dead");
      $("status").textContent = (msg.senders || []).length
        ? ("linked · " + (msg.active_sender || ""))
        : "waiting for robot beacon";
      return;
    }
    if (msg.type === "image") {
      showImage(msg.jpg_b64, msg.meta);
      return;
    }
    if (msg.type === "plot" && msg.data && msg.data.calib) {
      applyStatus(msg.data);
      return;
    }
    if (msg.calib) applyStatus(msg);
  }

  function connect() {
    if (es) es.close();
    es = new EventSource(api("/events"));
    es.onmessage = onEvent;
    es.onerror = function () {
      $("dot").className = "dot dead";
      $("status").textContent = "sse reconnecting…";
    };
  }

  function sendCmd(cmd) {
    if (cmd === "calibrate") {
      postCalib({
        cmd: "calibrate",
        model: $("model-sel").value,
        release_object: $("chk-ro").checked,
      });
      return;
    }
    fetch(api("/api/calib") + "?cmd=" + encodeURIComponent(cmd)).catch(function () {});
  }

  function pushModel() {
    postCalib({
      cmd: "set_model",
      model: $("model-sel").value,
      release_object: $("chk-ro").checked,
    });
  }

  document.querySelectorAll(".btns button").forEach(function (btn) {
    btn.addEventListener("click", function () {
      sendCmd(btn.getAttribute("data-cmd"));
    });
  });

  $("model-sel").addEventListener("change", pushModel);
  $("chk-ro").addEventListener("change", pushModel);

  (function setupExposure() {
    var exp = $("exp");
    if (!exp) return;
    setExpLabel(exp.value);
    exp.addEventListener("input", function () {
      setExpLabel(exp.value);
      if (expTimer) clearTimeout(expTimer);
      expTimer = setTimeout(function () {
        sendExposure(exp.value);
      }, 120);
    });
  })();

  $("sender-sel").addEventListener("change", function () {
    fetch(api("/select") + "?sender=" + encodeURIComponent($("sender-sel").value));
  });

  window.addEventListener("keydown", function (e) {
    if (e.target && (e.target.tagName === "INPUT" || e.target.tagName === "SELECT")) return;
    var map = {
      " ": "add", a: "add", A: "add",
      c: "calibrate", C: "calibrate",
      d: "drop", D: "drop",
      r: "reset", R: "reset",
      u: "undistort", U: "undistort",
      s: "save", S: "save",
    };
    if (map[e.key]) {
      e.preventDefault();
      sendCmd(map[e.key]);
    }
  });

  if (iid) {
    window.addEventListener("pagehide", function () {
      var url = "/api/instances/" + iid + "/stop?forget=1";
      if (navigator.sendBeacon) navigator.sendBeacon(url, "");
    });
  }

  setInterval(function () {
    $("stats").textContent = (pkt - lastPkt) + " pkt/s";
    lastPkt = pkt;
  }, 1000);

  (function setupSplitter() {
    var KEY = "rdbg.calibrate.panelW";
    var panel = $("panel");
    var split = $("splitter");
    var main = document.querySelector("main");
    if (!panel || !split || !main) return;

    function clamp(w) {
      var max = Math.floor(main.clientWidth * 0.7);
      return Math.max(200, Math.min(max, Math.floor(w)));
    }

    function apply(w) {
      panel.style.width = clamp(w) + "px";
    }

    try {
      var saved = parseInt(localStorage.getItem(KEY) || "", 10);
      if (saved) apply(saved);
      else apply(310);
    } catch (e) {
      apply(310);
    }

    var drag = null;
    split.addEventListener("pointerdown", function (e) {
      drag = {
        startX: e.clientX,
        startW: panel.getBoundingClientRect().width,
        id: e.pointerId,
      };
      split.classList.add("active");
      document.body.classList.add("resizing");
      try { split.setPointerCapture(e.pointerId); } catch (err) {}
      e.preventDefault();
    });

    function endDrag() {
      if (!drag) return;
      drag = null;
      split.classList.remove("active");
      document.body.classList.remove("resizing");
      try {
        localStorage.setItem(KEY, String(Math.round(panel.getBoundingClientRect().width)));
      } catch (err) {}
    }

    split.addEventListener("pointermove", function (e) {
      if (!drag) return;
      apply(drag.startW - (e.clientX - drag.startX));
    });
    split.addEventListener("pointerup", endDrag);
    split.addEventListener("pointercancel", endDrag);

    window.addEventListener("resize", function () {
      apply(panel.getBoundingClientRect().width);
    });
  })();

  connect();
})();
