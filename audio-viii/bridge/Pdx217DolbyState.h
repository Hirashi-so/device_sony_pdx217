// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <charconv>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace android {

struct Pdx217DolbyState {
    bool dsEnabled = false;
    bool gameEq = false;
    bool spatialContents = false;
    int32_t profile = 0;
    std::string codec = "None";
    std::string package;
    std::string mode = "spatial";
    std::string custom;

    static bool prioritizedApp(std::string_view package) {
        // Match the verified VIII audio application list using its prefix semantics.
        constexpr std::string_view apps[] = {
            "com.spotify.music",
            "com.google.android.apps.youtube.music",
            "com.tencent.qqmusic",
            "com.amazon.mp3",
            "deezer.android.app",
            "jp.linecorp.linemusic.android",
            "com.apple.android.music",
            "fm.awa.liverpool",
            "com.nttdocomo.android.dhits",
            "jp.co.labelgate.moratouch",
            "com.aspiro.tidal",
            "com.pandora.android",
            "com.tencent.ibg.joox",
            "mbinc12.mb32",
            "com.netease.cloudmusic",
            "com.kddi.android.UtaPass",
            "com.sonyericsson.music",
            "com.soundcloud.android",
            "com.now.moov",
            "com.skysoft.kkbox.android",
            "com.kugou.android",
            "cn.kuwo.player",
            "com.ting.mp3.android",
            "ru.yandex.music",
            "com.uma.musicvk",
            "com.zvooq.openplay",
            "ru.mts.music.android",
            "com.sony.songpal",
            "com.qobuz.music",
            "com.apple.android.music.classical",
            "jp.co.rakuten.music",
            "com.mixcloud.player",
            "com.maxmpz.audioplayer",
            "com.rhmsoft.pulsar",
            "in.krosbits.musicolet",
            "com.aimp.player",
            "com.onkyo.jp.musicplayer",
            "com.deutschegrammophon.stageplus",
            "jp.co.korg.liveextremeexperience.android",
            "net.nugs.multiband",
            "com.audioaddict.jr",
        };
        for (auto app : apps) {
            if (package.substr(0, app.size()) == app) return true;
        }
        return false;
    }

    bool prioritized() const {
        // The VIII product uses audio setting UI version 3.
        if (!dsEnabled || gameEq || spatialContents) return false;
        if (mode == "recommend" || mode == "spatial") return !prioritizedApp(package);
        if (mode == "hires") return false;
        if (mode == "custom") {
            const auto comma = custom.find(',');
            std::string_view token(custom);
            if (prioritizedApp(package)) token = token.substr(0, comma);
            else if (comma != std::string::npos) {
                token.remove_prefix(comma + 1);
                token = token.substr(0, token.find(','));
            } else return false;
            return token == "dolby";
        }
        return false;
    }

    static bool integer(std::string_view value, int32_t& number) {
        if (value.empty()) return false;
        const auto result = std::from_chars(value.data(), value.data() + value.size(), number);
        return result.ec == std::errc{} && result.ptr == value.data() + value.size();
    }

    bool update(std::string_view key, std::string_view value) {
        int32_t number = 0;
        if (key == "dle_ds_state") {
            if (value == "true" || value == "false") dsEnabled = value == "true";
        } else if (key == "dolby_dap_enable") {
            if (value == "0" || value == "1") dsEnabled = value == "1";
        } else if (key == "somc_eq_enable") {
            if (integer(value, number)) gameEq = number > 0;
        } else if (key == "360ra_contents") {
            if (integer(value, number)) spatialContents = number > 0;
        } else if (key == "dle_profile") {
            if (integer(value, number)) profile = number;
        } else if (key == "dl_dec_type") {
            codec.assign(value.substr(0, 127));
        } else if (key == "package_name") {
            package.assign(value.substr(0, 127));
        } else if (key == "somc-audioeffect-mode") {
            mode.assign(value.substr(0, 127));
        } else if (key == "somc-audioeffect-custom-effect") {
            custom.assign(value.substr(0, 127));
        } else return false;
        return true;
    }

    static bool queryKey(std::string_view key) {
        return key == "dolby_enable" || key == "dle_ds_state" ||
               key == "dle_profile" || key == "dl_dec_type";
    }

    std::string query(std::string_view key, bool available) const {
        if (key == "dolby_enable") return available && prioritized()
                 ? "dolby_enable=1" : "dolby_enable=0";
        if (key == "dle_ds_state") return dsEnabled ? "dle_ds_state=true" : "dle_ds_state=false";
        if (key == "dle_profile") return "dle_profile=" + std::to_string(profile);
        if (key == "dl_dec_type") return "dl_dec_type=" + codec;
        return {};
    }
};

} // namespace android
