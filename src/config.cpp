//
//  config.cpp
//  Player
//
//  Created by ゾロアーク on 11/21/20.
//

#include "config.h"
#include <SDL_filesystem.h>
#include <assert.h>

#include <stdint.h>
#include <algorithm>
#include <vector>

#include "filesystem/filesystem.h"
#include "util/exception.h"
#include "util/debugwriter.h"
#include "util/sdl-util.h"
#include "util/util.h"

#include "util/json5pp.hpp"

#include "util/iniconfig.h"
#ifdef __vita__
#include "filesystem/vita-content.h"
#ifdef MKXPZ_PROTO_LAUNCHER
#include "vita_proto_launcher.h"
#endif
#include <sys/stat.h>
#include <cstdio>
#include <cstring>
#endif
#include "util/encoding.h"

#include "system/system.h"


namespace json = json5pp;

std::string prefPath(const char *org, const char *app) {
    char *path = SDL_GetPrefPath(org, app);
    if (!path)
        return std::string("");
    std::string ret(path);
    SDL_free(path);
    return ret;
}

void fillStringVec(json::value &item, std::vector<std::string> &vector) {
    if (!item.is_array()) {
        if (item.is_string()) {
            vector.push_back(item.as_string());
        }
        return;
    }
    auto &array = item.as_array();
    for (size_t i = 0; i < array.size(); i++) {
        if (!array[i].is_string())
            continue;
        
        vector.push_back(array[i].as_string());
    }
}

bool copyObject(json::value &dest, json::value &src, const char *objectName = "") {
    assert(dest.is_object());
    if (src.is_null())
        return false;
    
    if (!src.is_object())
        return false;
    
    auto &srcVec = src.as_object();
    auto &destVec = dest.as_object();
    
    for (auto it : srcVec) {
        // Specifically processs this object later.
        if (it.second.is_object() && destVec[it.first].is_object())
            continue;
        
        if ((it.second.is_array() && destVec[it.first].is_array())    ||
            (it.second.is_number() && destVec[it.first].is_number())  ||
            (it.second.is_string() && destVec[it.first].is_string())  ||
            (it.second.is_boolean() && destVec[it.first].is_boolean()) ||
            (destVec[it.first].is_null()))
        {
            destVec[it.first] = it.second;
        }
        else {
            Debug() << "Invalid variable in configuration:" << objectName << it.first;
        }
    }
    return true;
}

bool getEnvironmentBool(const char *env, bool defaultValue) {
    const char *e = SDL_getenv(env);
    if (!e)
        return defaultValue;
    
    if (!strcmp(e, "0"))
        return false;
    else if (!strcmp(e, "1"))
        return true;
    
    return defaultValue;
}

json::value readConfFile(const char *path) {
    
    json::value ret(0);
    if (!mkxp_fs::fileExists(path)) {
        return json::object({});
    }
    
    try {
        std::string cfg = mkxp_fs::contentsOfFileAsString(path);
        ret = json::parse5(Encoding::convertString(cfg));
    }
    catch (const std::exception &e) {
        Debug() << "Failed to parse" << path << ":" << e.what();
    }
    catch (const Exception &e) {
        Debug() << "Failed to parse" << path << ":" << "Unknown encoding";
    }
    
    if (!ret.is_object())
        ret = json::object({});
    
    return ret;
}

#define CONF_FILE "mkxp.json"

Config::Config() {}

void Config::read(int argc, char *argv[]) {
    auto optsJ = json::object({
        {"rgssVersion", 0},
        {"debugMode", false},
        {"displayFPS", false},
        {"printFPS", false},
        {"performanceMetrics", 0},
        {"fastForward", true},
        {"crashRescue", true},
        {"powerSaving", false},
        {"powerLog", false},
        {"audioBoost", 100},
        {"textureDepth", 16},
        {"winResizable", true},
        {"fullscreen", false},
        {"fixedAspectRatio", true},
        {"smoothScaling", 0},
        {"smoothScalingDown", 0},
        {"bitmapSmoothScaling", 0},
        {"bitmapSmoothScalingDown", 0},
        {"smoothScalingMipmaps", false},
        {"bicubicSharpness", 100},
#ifdef MKXPZ_SSL
        {"xbrzScalingFactor", 1.},
#endif
        {"enableHires", false},
        {"textureScalingFactor", 1.},
        {"framebufferScalingFactor", 1.},
        {"atlasScalingFactor", 1.},
        {"vsync", false},
        {"defScreenW", 0},
        {"defScreenH", 0},
        {"windowTitle", ""},
        {"fixedFramerate", 0},
        {"frameSkip", false},
        {"syncToRefreshrate", false},
        {"solidFonts", json::array({})},
#if defined(__APPLE__) && defined(__aarch64__)
        {"preferMetalRenderer", true},
#else
        {"preferMetalRenderer", false},
#endif
        {"subImageFix", false},
        {"vitaKeepAwake", false},
        {"vitaPadHistory", true},
        {"vitaMainReserveMB", 76},
        {"vitaPadTest", false},
#ifdef __WIN32__
        {"enableBlitting", false},
#else
        {"enableBlitting", true},
#endif
        {"integerScalingActive", false},
        {"integerScalingLastMile", true},
        {"maxTextureSize", 0},
        {"gameFolder", ""},
        {"anyAltToggleFS", false},
        {"enableReset", true},
        {"enableSettings", true},
        {"allowSymlinks", true},
        {"dataPathOrg", ""},
        {"dataPathApp", ""},
        {"iconPath", ""},
        {"execName", "Game"},
#ifdef MKXPZ_VITA_FLUIDLITE
        {"midiSoundFont", "app0:/TimGM6mb.sf2"},
#else
        {"midiSoundFont", ""},
#endif
        {"midiChorus", false},
        {"midiReverb", false},
#ifdef __vita__
        /* RPG Maker itself has no small sound effect limit; 6 voices cut off
         * sounds in busy scenes (LISA: The Joyful archers, issue 21). */
        {"SESourceCount", 59},
#else
        {"SESourceCount", 6},
#endif
        {"BGMTrackCount", 1},
        {"customScript", ""},
        {"pathCache", true},
        {"useScriptNames", true},
        {"preloadScript", json::array({})},
        {"postloadScript", json::array({})},
        {"RTP", json::array({})},
        {"vitaAutoRtp", true},
        {"vitaRtpRoot", "ux0:/data/hardrpg/rtp"},
        {"vitaConfigPath", ""},
        {"patches", json::array({})},
        {"fontSub", json::array({})},
        {"fontScale", 0.0f},
        {"fontKerning", true},
        {"fontHinting", 3}, // TTF_HINTING_NONE
        {"fontHeightReporting", 0},
        {"fontOutlineCrop", true},
        {"rubyLoadpath", json::array({})},
        {"JITEnable", false},
        {"JITVerboseLevel", 0},
        {"JITMaxCache", 100},
        {"JITMinCalls", 10000},
        {"YJITEnable", false},
        {"dumpAtlas", false},
        {"bindingNames", json::object({
            {"a", "A"},
            {"b", "B"},
            {"c", "C"},
            {"x", "X"},
            {"y", "Y"},
            {"z", "Z"},
            {"l", "L"},
            {"r", "R"}
        })}
    });
    
    auto &opts = optsJ.as_object();
    
#define GUARD(exp) \
try { exp } catch (...) {}
    
    editor.debug = false;
    editor.battleTest = false;
    
    if (argc > 1) {
        if (!strcmp(argv[1], "debug") || !strcmp(argv[1], "test"))
            editor.debug = true;
        else if (!strcmp(argv[1], "btest"))
            editor.battleTest = true;
        
        for (int i = 1; i < argc; i++) {
            if (strcmp(argv[i], "debug"))
                launchArgs.push_back(argv[i]);
        }
    }
    
    json::value baseConf = readConfFile(CONF_FILE);
    copyObject(optsJ, baseConf);
    copyObject(opts["bindingNames"], baseConf.as_object()["bindingNames"], "bindingNames .");
    
#define SET_OPT_CUSTOMKEY(var, key, type) GUARD(var = opts[#key].as_##type();)
#define SET_OPT(var, type) SET_OPT_CUSTOMKEY(var, var, type)
#define SET_STRINGOPT(var, key) GUARD(var = std::string(opts[#key].as_string());)
    
    SET_STRINGOPT(gameFolder, gameFolder);
    SET_STRINGOPT(dataPathOrg, dataPathOrg);
    SET_STRINGOPT(dataPathApp, dataPathApp);
    SET_STRINGOPT(iconPath, iconPath);
    SET_STRINGOPT(execName, execName);
    SET_OPT(allowSymlinks, boolean);
    SET_OPT(pathCache, boolean);
    SET_OPT_CUSTOMKEY(jit.enabled, JITEnable, boolean);
    SET_OPT_CUSTOMKEY(jit.verboseLevel, JITVerboseLevel, integer);
    SET_OPT_CUSTOMKEY(jit.maxCache, JITMaxCache, integer);
    SET_OPT_CUSTOMKEY(jit.minCalls, JITMinCalls, integer);
    SET_OPT_CUSTOMKEY(yjit.enabled, YJITEnable, boolean);
    SET_OPT(rgssVersion, integer);
    SET_OPT(defScreenW, integer);
    SET_OPT(defScreenH, integer);

#ifdef MKXPZ_PROTO_LAUNCHER
    // Prototype multi-game picker: an empty gameFolder means "ask the
    // player", filled in before the normal chdir/ini flow runs.
    bool launcherMode = gameFolder.empty();
    if (launcherMode &&
        !protoLauncherPick(gameFolder, rgssVersion, rtps, vitaConfigPath, vitaRtpArchiveRoots,
                           true, &execName)) {
        throw Exception(Exception::MKXPError, "No game selected");
    }
    /* The hook derives the per-game sidecar from the pick; remember it so
     * the shipped base config cannot clobber it below. */
    const std::string hookVitaConfigPath = vitaConfigPath;
    const auto hookRtps = rtps;
#endif

    // Take a break real quick and witch to set game folder and read the game's ini
    if (!gameFolder.empty() && !mkxp_fs::setCurrentDirectory(gameFolder.c_str())) {
#ifdef __vita__
        // Vita: game folders come from user copies of official downloads whose
        // names contain spaces (e.g. "Ao Oni"). Earlier guides used the
        // space-stripped name, so retry with spaces removed before giving up.
        std::string spaceless = gameFolder;
        spaceless.erase(std::remove(spaceless.begin(), spaceless.end(), ' '), spaceless.end());
        if (spaceless != gameFolder && mkxp_fs::setCurrentDirectory(spaceless.c_str())) {
            gameFolder = spaceless;
        } else {
            throw Exception(Exception::MKXPError, "Unable to switch into gameFolder %s", gameFolder.c_str());
        }
#else
        throw Exception(Exception::MKXPError, "Unable to switch into gameFolder %s", gameFolder.c_str());
#endif
    }
    
    readGameINI();
    
    // Now check for an extra mkxp.conf in the user's save directory and merge anything else from that
    userConfPath = mkxp_fs::normalizePath(std::string(customDataPath + "/" CONF_FILE).c_str(), 0, 1);
    json::value userConf = readConfFile(userConfPath.c_str());
    copyObject(optsJ, userConf);

    /*
     * Standalone Vita releases may expose a small LiveArea configurator.
     * Keep its overrides in a dedicated file so the configurator never has
     * to rewrite the shipped mkxp.json or the user's ordinary mkxp.json.
     *
     * The path itself comes from the shipped/base configuration.  The
     * companion writes only known runtime options there.
     */
    SET_STRINGOPT(vitaConfigPath, vitaConfigPath);
#ifdef __vita__
#ifdef MKXPZ_PROTO_LAUNCHER
    if (!hookVitaConfigPath.empty())
        vitaConfigPath = hookVitaConfigPath;
    /* Launcher layers an engine-wide configurator file under the per-game
     * sidecar: base mkxp.json < launcher-config.json < config/<game>.json.
     * Missing files merge as empty, so a fresh install is just the base
     * config. Standalone bubbles never take this branch. */
    if (launcherMode) {
        json::value launcherConfig =
            readConfFile("ux0:/data/hardrpg/launcher-config.json");
        copyObject(optsJ, launcherConfig);
    }
#endif
    if (!vitaConfigPath.empty()) {
        json::value vitaConfig = readConfFile(vitaConfigPath.c_str());
#ifdef MKXPZ_PROTO_LAUNCHER
        /* copyObject replaces arrays; launcher per-game script lists must
         * EXTEND the engine-wide entries instead of dropping them. */
        json::value enginePreloads = opts["preloadScript"];
        json::value enginePostloads = opts["postloadScript"];
#endif
        copyObject(optsJ, vitaConfig);
#ifdef MKXPZ_PROTO_LAUNCHER
        /* Engine entries stay first; exact duplicates are skipped. */
        const char *appendKeys[] = {"preloadScript", "postloadScript"};
        json::value engineLists[] = {enginePreloads, enginePostloads};
        for (int ki = 0; ki < 2; ++ki) {
            if (!launcherMode || !engineLists[ki].is_array() ||
                !opts[appendKeys[ki]].is_array())
                continue;
            json::value::array_type &merged =
                opts[appendKeys[ki]].as_array();
            json::value::array_type &engine = engineLists[ki].as_array();
            for (size_t ei = engine.size(); ei-- > 0;) {
                if (!engine[ei].is_string())
                    continue;
                const std::string &entry = engine[ei].as_string();
                bool present = false;
                for (size_t mi = 0; mi < merged.size(); ++mi) {
                    if (merged[mi].is_string() &&
                        merged[mi].as_string() == entry) {
                        present = true;
                        break;
                    }
                }
                if (!present)
                    merged.insert(merged.begin(), json::value(entry));
            }
        }
#endif
    }
#endif
    
    // now RESUME
    
    SET_OPT(debugMode, boolean);
    SET_OPT(displayFPS, boolean);
    SET_OPT(printFPS, boolean);
    SET_OPT(performanceMetrics, integer);
    if (performanceMetrics < 0 || performanceMetrics > 3) performanceMetrics = 0;
    SET_OPT(fastForward, boolean);
    SET_OPT(crashRescue, boolean);
    SET_OPT(powerSaving, boolean);
    SET_OPT(powerLog, boolean);
    SET_OPT(audioBoost, integer);
    if (audioBoost < 100 || audioBoost > 400)
        audioBoost = 100;
    SET_OPT(textureDepth, integer);
    if (textureDepth != 32)
        textureDepth = 16;
    SET_OPT(fullscreen, boolean);
    SET_OPT(fixedAspectRatio, boolean);
    SET_OPT(smoothScaling, integer);
    SET_OPT(smoothScalingDown, integer);
    SET_OPT(bitmapSmoothScaling, integer);
    SET_OPT(bitmapSmoothScalingDown, integer);
    SET_OPT(smoothScalingMipmaps, boolean);
    SET_OPT(bicubicSharpness, integer);
#ifdef MKXPZ_SSL
    SET_OPT(xbrzScalingFactor, integer);
#endif
    SET_OPT(enableHires, boolean);
    SET_OPT(textureScalingFactor, number);
    SET_OPT(framebufferScalingFactor, number);
    SET_OPT(atlasScalingFactor, number);
    SET_OPT(winResizable, boolean);
    SET_OPT(vsync, boolean);
    SET_STRINGOPT(windowTitle, windowTitle);
    SET_OPT(fixedFramerate, integer);
    SET_OPT(frameSkip, boolean);
    SET_OPT(syncToRefreshrate, boolean);
    fillStringVec(opts["solidFonts"], solidFonts);
    for (std::string & solidFont : solidFonts)
        std::transform(solidFont.begin(), solidFont.end(), solidFont.begin(),
            [](unsigned char c) { return std::tolower(c); });
#ifdef __APPLE__
    SET_OPT(preferMetalRenderer, boolean);
#endif
    SET_OPT(subImageFix, boolean);
    SET_OPT(vitaKeepAwake, boolean);
    SET_OPT(vitaPadHistory, boolean);
    SET_OPT(vitaMainReserveMB, integer);
    if (vitaMainReserveMB < 48 || vitaMainReserveMB > 128)
        vitaMainReserveMB = 76;
    SET_OPT(vitaPadTest, boolean);
    SET_OPT(enableBlitting, boolean);
    SET_OPT_CUSTOMKEY(integerScaling.active, integerScalingActive, boolean);
    SET_OPT_CUSTOMKEY(integerScaling.lastMileScaling, integerScalingLastMile, boolean);
    SET_OPT(maxTextureSize, integer);
    SET_OPT(anyAltToggleFS, boolean);
    SET_OPT(enableReset, boolean);
    SET_OPT(enableSettings, boolean);
    SET_STRINGOPT(midi.soundFont, midiSoundFont);
#ifdef MKXPZ_VITA_FLUIDLITE
    if (midi.soundFont.empty()) midi.soundFont = "app0:/TimGM6mb.sf2";
#endif
    SET_OPT_CUSTOMKEY(midi.chorus, midiChorus, boolean);
    SET_OPT_CUSTOMKEY(midi.reverb, midiReverb, boolean);
    SET_OPT_CUSTOMKEY(SE.sourceCount, SESourceCount, integer);
    SET_OPT_CUSTOMKEY(BGM.trackCount, BGMTrackCount, integer);
    SET_STRINGOPT(customScript, customScript);
    SET_OPT(useScriptNames, boolean);
    SET_OPT(dumpAtlas, boolean);
    
    fillStringVec(opts["preloadScript"], preloadScripts);
    fillStringVec(opts["postloadScript"], postloadScripts);
    fillStringVec(opts["RTP"], rtps);
#ifdef MKXPZ_PROTO_LAUNCHER
    // The browser has validated these exact packs, including their ZIP roots.
    // Keep the handoff after loading base and per-game settings.
    if (launcherMode && !hookRtps.empty()) rtps = hookRtps;
#endif
    SET_OPT(vitaAutoRtp, boolean);
    SET_STRINGOPT(vitaRtpRoot, vitaRtpRoot);
#ifdef __vita__
    // Resolve only after base and user options are loaded. readGameINI() runs
    // earlier to discover the save directory, before RTP settings are ready.
    if (vitaAutoRtp && rtps.empty() && customScript.empty()) {
        SDLRWStream rtpIni((execName + ".ini").c_str(), "r");
        INIConfiguration ic;
        if (rtpIni && ic.load(rtpIni.stream())) {
            try {
                rtps = VitaContent::declaredRtpPaths(ic, vitaRtpRoot,
                    [](const std::string &path) {
                        struct stat st;
                        return stat(path.c_str(), &st) == 0;
                    });
            } catch (const std::invalid_argument &e) {
                throw Exception(Exception::MKXPError, "%s", e.what());
            }
        }
    }
#endif
    fillStringVec(opts["patches"], patches);
    fillStringVec(opts["fontSub"], fontSubs);
#ifdef __vita__
    /* Games released on desktop mkxp (To the Moon and the other Freebird
     * titles) keep sound and text in archives beside the game and name them
     * as RTP in their own mkxp.conf, with the font substitutions they need.
     * Honour those two keys from the game's file, and mount the Freebird
     * archive names even when the file was not copied over. Only a plain name
     * inside the game folder that really is an archive is mounted: a mount
     * that fails stops the boot. */
    if (!gameFolder.empty() && gameFolder != "app0:/stub" && customScript.empty()) {
        std::vector<std::string> wanted = {"Audio.dat", "lang.dat"};
        if (FILE *conf = fopen((gameFolder + "/mkxp.conf").c_str(), "rb")) {
            char line[512];
            for (int lines = 0; lines < 512 && fgets(line, sizeof(line), conf); ++lines) {
                std::string text(line);
                while (!text.empty() && (text.back() == '\n' || text.back() == '\r' || text.back() == ' '))
                    text.pop_back();
                if (text.compare(0, 4, "RTP=") == 0)
                    wanted.push_back(text.substr(4));
                else if (text.compare(0, 8, "fontSub=") == 0 && text.find('>') != std::string::npos &&
                         std::find(fontSubs.begin(), fontSubs.end(), text.substr(8)) == fontSubs.end())
                    fontSubs.push_back(text.substr(8));
            }
            fclose(conf);
        }
        for (const std::string &name : wanted) {
            if (name.empty() || name.size() > 128 || name[0] == '.' ||
                name.find_first_of("/\\:") != std::string::npos)
                continue;
            const std::string path = gameFolder + "/" + name;
            if (std::find(rtps.begin(), rtps.end(), path) != rtps.end())
                continue;
            unsigned char magic[8] = {0};
            FILE *archive = fopen(path.c_str(), "rb");
            if (!archive)
                continue;
            const size_t got = fread(magic, 1, sizeof(magic), archive);
            fclose(archive);
            if (got == sizeof(magic) &&
                (!memcmp(magic, "RGSSAD\0", 7) || !memcmp(magic, "PK\3\4", 4)))
                rtps.push_back(path);
        }
    }
#endif
    for (std::string & fontSub : fontSubs)
        std::transform(fontSub.begin(), fontSub.end(), fontSub.begin(),
            [](unsigned char c) { return std::tolower(c); });
    SET_OPT(fontScale, number);
    SET_OPT(fontKerning, boolean);
    SET_OPT(fontHinting, integer);
    SET_OPT(fontHeightReporting, integer);
    SET_OPT(fontOutlineCrop, boolean);
    fillStringVec(opts["rubyLoadpath"], rubyLoadpaths);
    
    auto &bnames = opts["bindingNames"].as_object();
    
#define BINDING_NAME(btn) kbActionNames.btn = bnames[#btn].as_string()
    BINDING_NAME(a);
    BINDING_NAME(b);
    BINDING_NAME(c);
    BINDING_NAME(x);
    BINDING_NAME(y);
    BINDING_NAME(z);
    BINDING_NAME(l);
    BINDING_NAME(r);
    
    rgssVersion = clamp(rgssVersion, 0, 3);
    SE.sourceCount = clamp(SE.sourceCount, 1, 64);
    BGM.trackCount = clamp(BGM.trackCount, 1, 16);
#ifdef __vita__
    /* deps/openal-vita.c has 64 sources: keep 4 for BGS, ME and the two movie
     * players, the rest for BGM tracks and sound effect voices. */
    BGM.trackCount = clamp(BGM.trackCount, 1, 8);
    SE.sourceCount = clamp(SE.sourceCount, 1, 64 - 4 - BGM.trackCount);
#endif
    
    // Determine whether to open a console window on... Windows
    winConsole = getEnvironmentBool("MKXPZ_WINDOWS_CONSOLE", editor.debug);
    
#ifdef __APPLE__
    // Determine whether to use the Metal renderer on macOS
    // Environment variable takes priority over the json setting
    preferMetalRenderer = isMetalSupported() && getEnvironmentBool("MKXPZ_MACOS_METAL", preferMetalRenderer);
#endif
    
    // Determine whether to allow manual selection of a game folder on startup
    // Only works on macOS atm, mainly used to test games located outside of the bundle.
    // The config is re-read after the window is already created, so some entries
    // may not take effect
    manualFolderSelect = getEnvironmentBool("MKXPZ_FOLDER_SELECT", false);
    
    raw = optsJ;
}

static void setupScreenSize(Config &conf) {
    if (conf.defScreenW <= 0)
        conf.defScreenW = (conf.rgssVersion == 1 ? 640 : 544);
    
    if (conf.defScreenH <= 0)
        conf.defScreenH = (conf.rgssVersion == 1 ? 480 : 416);
}

bool Config::fontIsSolid(const char *fontName) const {
    for (std::string solidfont : solidFonts)
        if (!strcmp(solidfont.c_str(), fontName)) return true;
    
    return false;
}

void Config::readGameINI() {
    if (!customScript.empty()) {
        game.title = customScript.c_str();
        
        if (rgssVersion == 0)
            rgssVersion = 1;
        
        setupScreenSize(*this);
        
        return;
    }
    
    std::string iniFileName(execName + ".ini");
    SDLRWStream iniFile(iniFileName.c_str(), "r");
    
    bool convSuccess = false;
    if (iniFile)
    {
        INIConfiguration ic;
        if (ic.load(iniFile.stream()))
        {
            GUARD(game.title = ic.getStringProperty("Game", "Title"););
            GUARD(game.scripts = ic.getStringProperty("Game", "Scripts"););
            
            strReplace(game.scripts, '\\', '/');

            /* Only a plain relative path inside the game folder. */
            GUARD(game.containerArchive = ic.getStringProperty("Container", "RGSSAD"););
            strReplace(game.containerArchive, '\\', '/');
            if (game.containerArchive.empty() || game.containerArchive[0] == '/' ||
                game.containerArchive.find(':') != std::string::npos ||
                game.containerArchive.find("..") != std::string::npos)
                game.containerArchive.clear();
            
            if (game.title.empty()) {
                Debug() << iniFileName + ": Could not find Game.Title";
            }
            
            if (game.scripts.empty())
                Debug() << iniFileName + ": Could not find Game.Scripts";
        }
    }
    else
        Debug() << "Could not read" << iniFileName;
    
    try {
        game.title = Encoding::convertString(game.title);
        convSuccess = true;
    }
    catch (const Exception &e) {
        Debug() << iniFileName + ": Could not determine encoding of Game.Title";
    }
    
    if (game.title.empty() || !convSuccess)
        game.title = "mkxp-z";
    
    if (dataPathOrg.empty())
        dataPathOrg = ".";
    
    if (dataPathApp.empty())
        dataPathApp = game.title;
    
    customDataPath = mkxp_fs::normalizePath(prefPath(dataPathOrg.c_str(), dataPathApp.c_str()).c_str(), 0, 1);
    
    if (rgssVersion == 0) {
        /* Try to guess RGSS version based on Data/Scripts extension */
        rgssVersion = 1;
        
        if (!game.scripts.empty()) {
            const char *p = &game.scripts[game.scripts.size()];
            const char *head = &game.scripts[0];
            
            while (--p != head)
                if (*p == '.')
                    break;
            
            if (!strcmp(p, ".rvdata"))
                rgssVersion = 2;
            else if (!strcmp(p, ".rvdata2"))
                rgssVersion = 3;
        }
    }
    
    setupScreenSize(*this);
}
