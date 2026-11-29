// SPDX-License-Identifier: GPL-2.0-or-later
// The Disks window on the Mini's web page, and adding a disk during setup
// (disks_web.c has the other side). An upload goes in pieces of about 1 MB,
// compressed by the browser when it can, so a mostly empty disk goes fast
// and the page never holds more than a piece.
var MiniDisks = (function () {
  "use strict";
  var PIECE = 1 << 20;	// sent at a time
  var SPAN = 64 << 20;	// of the file, at most, in one compressed piece: an empty disk packs very small,
                        // and the Mini has to write all of it out before it answers
  var FORMATS = "A Mac disk image: .hda, .dsk, .img or .hfv, or a .zip with one inside.";
  var KEEP_OPEN = "Keep this page open until it's done. If your phone locks, the upload stops.";
  var ICON = '<svg class="dico" width="32" height="10" viewBox="0 0 32 10" shape-rendering="crispEdges" aria-hidden="true">' +
    '<rect x="1" y="1" width="30" height="8" fill="#fff"/><path d="M1 0h30v1H1zM0 1h1v8H0zM31 1h1v8h-1zM1 9h30v1H1zM4 6h2v1H4z"/></svg>';

  function esc(s) {
    return String(s).replace(/[&<>"']/g, function (c) {
      return { "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;", "'": "&#39;" }[c];
    });
  }
  function size(n) {
    var mb = n / 1048576;
    if (mb >= 1024) return (mb / 1024).toFixed(1).replace(/\.0$/, "") + " GB";
    return mb >= 1 ? Math.round(mb) + " MB" : (n ? Math.max(1, Math.round(n / 1024)) : 0) + " KB";
  }
  function quoted(s) { return "“" + s + "”"; }
  function post(url, fields) {
    var body = Object.keys(fields || {}).map(function (k) { return k + "=" + encodeURIComponent(fields[k]); }).join("&");
    return fetch(url, { method: "POST", body: body, headers: { "Content-Type": "application/x-www-form-urlencoded" } })
      .then(function (r) { return r.json(); });
  }
  function list() {
    return fetch("/disks.json", { cache: "no-store" }).then(function (r) { return r.json(); });
  }
  function bar(fraction) {
    return '<div class="prog"><i style="width:' + Math.round(Math.max(0, Math.min(1, fraction)) * 100) + '%"></i></div>';
  }

  // ------------------------------------------------------------ upload
  async function upload(file, progress) {
    var head = new Uint8Array(await file.slice(0, 4).arrayBuffer());
    var zip = head[0] === 0x50 && head[1] === 0x4b && head[2] === 3 && head[3] === 4;
    var deflate = !zip && typeof CompressionStream === "function";
    var sent = 0, read = 0, result = null;
    async function piece(blob, last) {
      var r = await fetch("/disks/upload", { method: "POST", body: blob, headers: {
        "X-Disk-Name": encodeURIComponent(file.name), "X-Disk-Size": String(file.size), "X-Disk-Offset": String(sent),
        "X-Disk-Done": String(read), "X-Disk-Deflate": deflate ? "1" : "0", "X-Disk-Last": last ? "1" : "0" } });
      var j = await r.json();
      if (j.error) { var e = new Error(j.error); e.mini = true; throw e; }
      sent += blob.size;
      return j;
    }
    if (!deflate) {
      for (var o = 0; ; o += PIECE) {
        var end = Math.min(file.size, o + PIECE);
        read = end;
        result = await piece(file.slice(o, end), end >= file.size);
        progress(file.size ? read / file.size : 1);
        if (end >= file.size) return result;
      }
    }
    var counter = new TransformStream({ transform: function (chunk, c) { read += chunk.byteLength; c.enqueue(chunk); } });
    var reader = file.stream().pipeThrough(counter).pipeThrough(new CompressionStream("deflate-raw")).getReader();
    var parts = [], have = 0, from = 0;
    for (;;) {
      var x = await reader.read();
      if (!x.done) { parts.push(x.value); have += x.value.byteLength; }
      if (have >= PIECE || (have && read - from >= SPAN) || x.done) {
        result = await piece(new Blob(parts), x.done);
        parts = []; have = 0; from = read;
        progress(file.size ? read / file.size : 1);
      }
      if (x.done) return result;
    }
  }

  // The add form: upload, or paste a link. opts.done(file) once an upload is
  // in; opts.linked() once a link is downloading; opts.cancel() if offered.
  function addForm(el, opts, error) {
    el.innerHTML = (error ? '<div class="err">' + esc(error) + "</div>" : "") +
      (opts.heading ? "<p><b>Add a disk</b></p>" : "") +
      '<p class="small">' + FORMATS + "</p>" +
      '<label for="dfile">Upload the disk image</label><input id="dfile" type="file">' +
      '<button id="dup" type="button">Use this file</button><p class="or">or</p>' +
      '<label for="durl">Paste its download link</label>' +
      '<input id="durl" type="url" inputmode="url" autocapitalize="off" autocorrect="off" spellcheck="false" placeholder="https://…">' +
      '<button id="dlink" type="button">Download it</button>' +
      (opts.note ? '<p class="small" style="margin-top:22px">' + opts.note + "</p>" : "") +
      (opts.cancel ? '<p class="or"><a href="#" id="dcancel">Cancel</a></p>' : "");
    var $ = function (id) { return el.querySelector("#" + id); };
    if (opts.cancel) $("dcancel").onclick = function (e) { e.preventDefault(); opts.cancel(); };
    $("dup").onclick = function () {
      var f = $("dfile").files[0];
      if (!f) return;
      opts.busy && opts.busy(true);
      var show = function (fraction) {
        el.innerHTML = "<p>Sending <b>" + esc(f.name) + "</b> to your Mini…</p>" + bar(fraction) +
          '<p class="small">' + Math.floor(fraction * 100) + "% · " + size(fraction * f.size) + " of " + size(f.size) + "</p>" +
          '<p class="small">' + KEEP_OPEN + "</p>";
      };
      show(0);
      upload(f, show).then(function (j) {
        opts.busy && opts.busy(false);
        opts.done(j.file);
      }, function (e) {
        opts.busy && opts.busy(false);
        addForm(el, opts, e.mini ? e.message : "The upload stopped part way. Try again, and keep the page open until it’s done.");
      });
    };
    $("dlink").onclick = function () {
      var u = $("durl").value.trim();
      if (!u) return;
      this.disabled = true;
      post("/disks/link", { url: u }).then(function (j) {
        if (j.error) addForm(el, opts, j.error);
        else opts.linked();
      }, function () { addForm(el, opts, "The Mini didn't answer. Try again."); });
    };
  }

  // ------------------------------------------------------------ setup
  function setupAdd(el) {
    addForm(el, {
      done: function () { location.href = "/"; },
      linked: function () { location.href = "/"; }
    });
  }

  // ------------------------------------------------------------ the Disks window
  function window_(body) {
    // watching: the job this page started (a link, our disk, a copy), once known; -1 while it's
    // the next one after watchFrom
    var data = null, mode = "list", watching = 0, watchFrom = 0, added = null, error = "", timer = 0;
    var restarting = false, wentDown = false, restartAt = 0;
    var ask = document.createElement("dialog");
    ask.className = "ask";
    document.body.appendChild(ask);

    function confirm(text, yes, then) {
      ask.innerHTML = "<p>" + esc(text) + '</p><div class="acts"><button class="no" type="button">Cancel</button>' +
        '<button class="yes" type="button">' + esc(yes) + "</button></div>";
      ask.querySelector(".no").onclick = function () { ask.close(); };
      ask.querySelector(".yes").onclick = function () { ask.close(); then(); };
      ask.showModal();
    }

    function poll(soon) {
      clearTimeout(timer);
      timer = setTimeout(refresh, soon ? 2000 : 15000);
    }

    function refresh() {
      list().then(function (j) {
        // Restarting: the Mini answers once more before it goes; wait until it's back
        if (restarting && !wentDown && Date.now() - restartAt < 20000) { poll(true); return; }
        data = j;
        if (restarting) { restarting = false; mode = "list"; }
        var job = j.job;
        if (watching === -1 && job.id > watchFrom) watching = job.id;
        if (watching > 0 && job.id === watching && job.state !== "running") {
          watching = 0;
          if (job.state === "failed") error = job.why;
          else if (job.kind === "l" || job.kind === "o") { added = job.file; mode = "added"; }
        }
        draw();
        poll(job.state === "running");
      }, function () {
        if (restarting) wentDown = true;
        poll(true);
      });
    }

    // Follow the next job the Mini starts: the one this page is asking for
    function watch() {
      watching = -1;
      watchFrom = data ? data.job.id : 0;
    }

    function find(file) {
      for (var i = 0; data && i < data.disks.length; i++) if (data.disks[i].file === file) return data.disks[i];
      return null;
    }

    function restart(file) {
      post("/disks/restart", file ? { file: file } : {}).then(function (j) {
        if (j.error) { error = j.error; mode = "list"; draw(); return; }
        going("Your Mac is restarting…");
      }, function () { error = "The Mini didn’t answer. Try again."; draw(); });
    }

    function going(text) {
      restarting = true;
      wentDown = false;
      restartAt = Date.now();
      body.innerHTML = "<p>" + text + "</p>";
      poll(true);
    }

    function jobBlock(job) {
      var f = job.total ? job.done / job.total : 0, pct = Math.floor(f * 100) + "%";
      if (job.kind === "c")
        return "<p>Sending <b>" + esc(job.name) + "</b> to this browser…</p>" + bar(f) +
          '<p class="small">' + pct + " · " + size(job.done) + " of " + size(job.total) + "</p>" +
          '<p class="small">Your Mac carries on when it’s done.</p>';
      if (job.kind === "o")
        return "<p>Getting Mac OS 8.1…</p>" + bar(f) + '<p class="small">' + pct + "</p>";
      if (job.kind === "l")
        return "<p>Downloading <b>" + esc(job.name) + "</b>…</p>" + bar(f) +
          '<p class="small">' + (job.total ? pct + " · " + size(job.done) + " of " + size(job.total) : size(job.done)) + "</p>";
      return "<p>A disk is coming in from another browser…</p>" + bar(f);
    }

    function draw() {
      if (mode === "add" || mode === "uploading" || restarting) return;
      if (!data) { body.innerHTML = '<p class="small">Looking at the SD card…</p>'; return; }
      if (mode === "added") {
        var d = find(added);
        var name = d ? d.name : added;
        body.innerHTML = "<p><b>" + esc(name) + "</b> is on the SD card.</p>" +
          "<p>Your Mac sees it after a restart. Anything not saved will be lost.</p>" +
          (d && d.boots ? '<label class="check"><input id="dstart" type="checkbox">Start up from it</label>' : "") +
          '<button id="drestart" type="button">Restart</button><p class="or"><a href="#" id="dlater">Later</a></p>';
        body.querySelector("#drestart").onclick = function () {
          var s = body.querySelector("#dstart");
          restart(s && s.checked ? added : "");
        };
        body.querySelector("#dlater").onclick = function (e) { e.preventDefault(); mode = "list"; draw(); };
        return;
      }
      var job = data.job, busy = job.state === "running", h = "";
      if (error) h += '<div class="err">' + esc(error) + "</div>";
      if (busy) h += jobBlock(job);
      var booting = data.disks.filter(function (d) { return d.boots; }).length;
      h += '<div class="disks">';
      data.disks.forEach(function (d, i) {
        var detail = (d.ours ? "Mac OS 8.1, our disk" : esc(d.file)) + " · " + size(d.size) +
          (d.boots ? "" : " · can’t start up the Mac");
        var acts = [];
        if (d.boots && !d.startup) acts.push('<a href="#" data-act="start" data-i="' + i + '">Start up from this</a>');
        acts.push('<a href="#" data-act="copy" data-i="' + i + '">Download</a>');
        if (!(d.boots && booting === 1)) acts.push('<a href="#" data-act="remove" data-i="' + i + '">Remove</a>');
        h += '<div class="disk">' + ICON + '<div><div class="n">' + esc(d.name) + '</div><div class="d">' + detail + "</div>" +
          (d.startup ? '<div class="starts">Starts up the Mac</div>' : "") +
          (busy ? "" : '<div class="acts">' + acts.join("") + "</div>") + "</div></div>";
      });
      if (!data.disks.length) h += '<p class="small">No disks on the SD card.</p>';
      h += '</div><p class="free">' + size(data.free) + " free on the SD card.</p>";
      if (!busy) {
        h += '<button id="dadd" type="button">Add a disk</button>';
        if (!data.ours) h += '<p class="or"><a href="#" id="dours">Get Mac OS 8.1 again</a></p>';
      }
      body.innerHTML = h;
      body.querySelectorAll("[data-act]").forEach(function (a) {
        a.onclick = function (e) {
          e.preventDefault();
          act(a.getAttribute("data-act"), data.disks[+a.getAttribute("data-i")]);
        };
      });
      var add = body.querySelector("#dadd");
      if (add) add.onclick = function () {
        error = "";
        mode = "add";
        addForm(body, {
          heading: true,
          note: size(data.free) + " free on the SD card. Your Mac keeps running while the disk comes in.",
          cancel: function () { mode = "list"; draw(); },
          busy: function (on) { mode = on ? "uploading" : "add"; },
          done: function (file) { added = file; mode = "added"; refresh(); },
          linked: function () { mode = "list"; watch(); refresh(); }
        });
      };
      var ours = body.querySelector("#dours");
      if (ours) ours.onclick = function (e) {
        e.preventDefault();
        watch();
        post("/disks/ours").then(function (j) {
          if (j.error) { error = j.error; watching = 0; }
          refresh();
        });
      };
    }

    function act(what, d) {
      error = "";
      if (what === "start")
        confirm("Start up from " + quoted(d.name) + "? Your Mac restarts. Anything not saved will be lost.", "Restart",
          function () { restart(d.file); });
      else if (what === "copy")
        confirm("Download a copy of " + quoted(d.name) + " (" + size(d.size) + ")? Your Mac pauses while it downloads and " +
          "carries on when it’s done.", "Download", function () {
            watch();
            var a = document.createElement("a");
            a.href = "/disks/copy?file=" + encodeURIComponent(d.file);
            a.download = d.file;
            document.body.appendChild(a);
            a.click();
            a.remove();
            setTimeout(refresh, 1500);
          });
      else if (what === "remove")
        confirm("Remove " + quoted(d.name) + " from the SD card? This can’t be undone. Your Mac restarts without it. " +
          "Anything not saved will be lost.", "Remove", function () {
            post("/disks/remove", { file: d.file }).then(function (j) {
              if (j.error) { error = j.error; draw(); return; }
              going("Removing it and restarting your Mac…");
            });
          });
    }

    refresh();
  }

  return { addForm: addForm, setupAdd: setupAdd, window: window_ };
})();
