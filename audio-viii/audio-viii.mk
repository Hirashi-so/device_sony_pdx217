# SPDX-License-Identifier: Apache-2.0

PRODUCT_SOONG_NAMESPACES += vendor/sony/pdx217


PRODUCT_COPY_FILES += device/sony/pdx217/audio-viii/audioserver-viii.rc:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/init/pdx217-audioserver-viii.rc \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/dsx_param_file.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/dsx_param_file.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaPCM48.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaPCM48.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaMP3_128.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaMP3_128.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaMP3_160.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaMP3_160.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaMP3_192.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaMP3_192.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaAAC64.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaAAC64.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaAAC128.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaAAC128.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaAAC256.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaAAC256.bin

PRODUCT_PACKAGES += Pdx217ViiiAudioHal \
    Pdx217ViiiAudioClient \
    Pdx217ViiiEffectWorker \
    Pdx217ViiiFx_libswdapaidl \
    Pdx217ViiiFx_libswgamedapaidl \
    Pdx217ViiiFx_libtsrmspataidl \
    Pdx217ViiiFx_libtsrupmixaidl \
    Pdx217ViiiFx_libdmshal \
    Pdx217ViiiFx_libaudioaidlcommon \
    Pdx217ViiiFx_libaudio_aidl_conversion_common_ndk \
    Pdx217ViiiFx_libXtcApi \
    Pdx217ViiiFx_libupmix_lib \
    Pdx217ViiiFx_libdapparamstorage \
    Pdx217ViiiFx_libdlbpreg \
    Pdx217ViiiFx_libspatializerparamstorage \
    Pdx217ViiiFx_libtsrspkenhance \
    Pdx217ViiiFx_libdlbdsservice \
    Pdx217ViiiFx_vendor_dolby_dms_V1_ndk \
    Pdx217ViiiFx_libaudio_resampler \
    Pdx217ViiiDms \
    Pdx217ViiiAudioApp_SoundEnhancement \
    Pdx217ViiiAudioApp_DseeService \
    Pdx217ViiiAudioApp_ExtendedAudioService \
    Pdx217ViiiAudioApp_daxService \
    Pdx217ViiiAudioApp_DolbySound \
    Pdx217ViiiAudioApp_AudioModeProvider \
    Pdx217ViiiAudioApp_ThreeSixtyRASystem \
    Pdx217ViiiAudioApp_ThreeSixtyRASettings

PRODUCT_COPY_FILES += device/sony/pdx217/audio-viii/bridge/dms-service.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/pdx217-dms-service.rc \
    vendor/sony/pdx217/audio-viii/stock/system_ext/framework/com.sony.soundenhancement.libs.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sony.soundenhancement.libs.jar \
    vendor/sony/pdx217/audio-viii/stock/system_ext/framework/com.sony.threesixtyra.audiofx.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sony.threesixtyra.audiofx.jar \
    vendor/sony/pdx217/audio-viii/stock/vendor/etc/audio_mspat_configuration.xml:$(TARGET_COPY_OUT_VENDOR)/etc/audio_mspat_configuration.xml \
    vendor/sony/pdx217/audio-viii/tuning/pdx217/dax-default.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-default.xml \
    vendor/sony/pdx217/audio-viii/tuning/pdx217/dax-default-spatializer.xml:$(TARGET_COPY_OUT_VENDOR)/etc/dolby/dax-default-spatializer.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/permissions/com.sonyericsson.soundenhancement.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/com.sonyericsson.soundenhancement.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/permissions/jp.co.sony.threesixtyra.system.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/jp.co.sony.threesixtyra.system.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/permissions/com.sony.360ra.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/com.sony.360ra.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/sysconfig/config_com.sonyericsson.soundenhancement_preferences.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/config_com.sonyericsson.soundenhancement_preferences.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/default-permissions/exceptions-soundenhancement.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/default-permissions/exceptions-soundenhancement.xml \
    vendor/sony/pdx217/audio-viii/stock/system_ext/etc/permissions/com.sony.soundenhancement.libs.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sony.soundenhancement.libs.xml \
    vendor/sony/pdx217/audio-viii/stock/system_ext/etc/permissions/com.sony.audioeffect.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sony.audioeffect.xml \
    vendor/sony/pdx217/audio-viii/stock/system_ext/etc/permissions/com.sony.threesixtyra.audiofx.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sony.threesixtyra.audiofx.xml \
    vendor/sony/pdx217/audio-viii/stock/system_ext/etc/permissions/com.dolby.daxservice.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.dolby.daxservice.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/sysconfig/com.dolby.daxappui2.enable.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/com.dolby.daxappui2.enable.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/sysconfig/com.dolby.daxservice.enable.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/com.dolby.daxservice.enable.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/default-permissions/default-permissions-360ra.apps.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/default-permissions/default-permissions-360ra.apps.xml \
    vendor/sony/pdx217/audio-viii/stock/system_ext/etc/permissions/com.sonymobile.audioutil.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonymobile.audioutil.xml

PRODUCT_VENDOR_PROPERTIES += ro.vendor.audio.setting_ui_version=3

PRODUCT_COPY_FILES += device/sony/pdx217/audio-viii/permissions/pdx217-viii-audio-product.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/pdx217-viii-audio-product.xml




PRODUCT_VENDOR_PROPERTIES += ro.vendor.dolby.dax.version=DAX3_3.13.0.9_r1

PRODUCT_PACKAGES += \
    Pdx217ViiiFx_libswspatializeraidl \
    Pdx217ViiiFx_libtsrspataidl


PRODUCT_PACKAGES += Pdx217ViiiAudioSettings

DEVICE_PACKAGE_OVERLAYS += device/sony/pdx217/audio-viii/settings-overlay

# Keep stock PDX217 capture processing separate from the common effects configuration.
PRODUCT_COPY_FILES += device/sony/pdx217/audio-viii/policy/audio-effects-pdx217.xml:$(TARGET_COPY_OUT_ODM)/etc/audio_effects.xml

PRODUCT_PACKAGES += Pdx217ViiiFx_libdlbvolaidl

PRODUCT_PACKAGES += Pdx217ViiiPolicyRoute

# PRO-I physical speaker parameters for the VIII Sony audio engine.
PRODUCT_COPY_FILES += \
    vendor/sony/pdx217/audio-viii/tuning/pdx217/speaker/XTC_speaker_coef.hki:$(TARGET_COPY_OUT_VENDOR)/etc/XTC_speaker_coef.hki \
    vendor/sony/pdx217/audio-viii/tuning/pdx217/speaker/alc.speaker.bin:$(TARGET_COPY_OUT_VENDOR)/etc/alc.speaker.bin \
    vendor/sony/pdx217/audio-viii/tuning/pdx217/speaker/speaker.hki:$(TARGET_COPY_OUT_VENDOR)/etc/speaker.hki \
    vendor/sony/pdx217/audio-viii/tuning/pdx217/speaker/speaker.hki.config:$(TARGET_COPY_OUT_VENDOR)/etc/speaker.hki.config \
    device/sony/pdx217/audio-viii/speaker-tuning.rc:$(TARGET_COPY_OUT_VENDOR)/etc/init/pdx217-speaker-tuning.rc
