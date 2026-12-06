// File-backed Vorbis for stock MZ music; sound effects retain decoded buffers.
(function() {
    "use strict";
    const p = WebAudio.prototype;
    const guarded = ["_startLoading", "_startXhrLoading", "_startFetching",
        "_onXhrLoad", "_onFetch", "_realUrl", "_startPlaying", "_removeNodes",
        "isReady", "seek"];
    const stock = {};
    guarded.forEach(name => stock[name] = p[name]);
    const seCache = new Map();
    const SE_CACHE_LIMIT = 48;
    function seCacheGet(url) {
        const entry = seCache.get(url);
        if (!entry) return null;
        seCache.delete(url);
        seCache.set(url, entry);
        return entry;
    }
    function seCachePut(url, entry) {
        if (seCache.has(url)) seCache.delete(url);
        seCache.set(url, entry);
        while (seCache.size > SE_CACHE_LIMIT) {
            const oldest = seCache.keys().next().value;
            seCache.delete(oldest);
        }
    }
    window.__vitaInstallMzAudioStreams = function() {
        if (guarded.some(name => p[name] !== stock[name]) ||
            typeof stock._startLoading !== "function" ||
            typeof stock._realUrl !== "function") return false;
        const stockOnDecode = p._onDecode;
        function streamed(self) {
            return /^audio\/(bgm|bgs|me)\/[^?#]+\.ogg$/i.test(self._url || "");
        }
        function isCacheableSe(self) {
            return /^audio\/se\/[^?#]+$/i.test(self._url || "");
        }
        function load(self) {
            const wantUrl = self._realUrl();
            if (self._vitaAudio && self._vitaAudio.__streamId &&
                self._vitaAudio.__vitaUrl === wantUrl) {
                self._isLoaded = self._vitaAudio.readyState >= 2;
                self._isError = !self._isLoaded;
                if (self._isLoaded) self._onLoad();
                return;
            }
            if (self._vitaAudio) self._vitaAudio.dispose();
            const audio = self._vitaAudio = new Audio();
            audio.__vitaUrl = wantUrl;
            audio.src = wantUrl;
            audio.onended = () => self.stop();
            audio.load();
            self._isLoaded = audio.readyState >= 2;
            self._isError = !self._isLoaded;
            self._totalTime = audio.duration;
            self._sampleRate = audio.__nativeSampleRate;
            self._loopStartTime = audio.__nativeLoopStart;
            self._loopLengthTime = audio.__nativeLoopLength || audio.duration;
            self._loopStart = self._loopStartTime * self._sampleRate;
            self._loopLength = self._loopLengthTime * self._sampleRate;
            if (self._isLoaded) self._onLoad();
        }
        p._startLoading = function() {
            if (streamed(this)) {
                load(this);
                return;
            }
            if (isCacheableSe(this)) {
                const cached = seCacheGet(this._url);
                if (cached && cached.buffer) {
                    this._isLoaded = true;
                    this._isError = false;
                    this._sampleRate = cached.sampleRate;
                    this._loopStart = cached.loopStart;
                    this._loopLength = cached.loopLength;
                    stockOnDecode.call(this, cached.buffer);
                    return;
                }
            }
            return stock._startLoading.apply(this, arguments);
        };
        if (typeof stockOnDecode === "function") {
            p._onDecode = function(buffer) {
                if (isCacheableSe(this) && buffer && buffer.duration > 0 && buffer.duration <= 8) {
                    seCachePut(this._url, {
                        buffer: buffer,
                        sampleRate: this._sampleRate || 0,
                        loopStart: this._loopStart || 0,
                        loopLength: this._loopLength || 0
                    });
                }
                return stockOnDecode.apply(this, arguments);
            };
        }
        p.isReady = function() {
            return streamed(this) ? this._isLoaded && !this._isError :
                stock.isReady.apply(this, arguments);
        };
        p._startPlaying = function(offset) {
            if (!streamed(this)) return stock._startPlaying.apply(this, arguments);
            // Reuse the already-opened Vorbis stream from _startLoading instead of
            // disposing and re-opening it on every play().
            if (!this._vitaAudio || !this._vitaAudio.__streamId) load(this);
            if (this._isError || !this._vitaAudio) return;
            this._sourceNodes = [];
            this._gainNode = null;
            this._pannerNode = null;
            this._createPannerNode();
            this._createGainNode();
            const audio = this._vitaAudio;
            audio.onended = () => this.stop();
            audio.__nativeGain = this._gainNode.gain;
            audio.__nativeMasterGain = WebAudio._masterGainNode.gain;
            audio.loop = !!this._loop;
            audio.currentTime = offset || 0;
            audio.play();
        };
        p._removeNodes = function() {
            if (!streamed(this)) return stock._removeNodes.apply(this, arguments);
            if (this._vitaAudio) {
                this._vitaAudio.onended = null;
                this._vitaAudio.dispose();
                this._vitaAudio = null;
            }
            this._sourceNodes = [];
            this._gainNode = null;
            this._pannerNode = null;
        };
        p.seek = function() {
            return streamed(this) ? (this._vitaAudio ? this._vitaAudio.currentTime : 0) :
                stock.seek.apply(this, arguments);
        };
        // Prevent a second installation from wrapping the same methods again.
        window.__vitaInstallMzAudioStreams = () => true;
        return true;
    };
})();
