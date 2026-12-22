# SPDX-License-Identifier: Apache-2.0

PRODUCT_SOONG_NAMESPACES += vendor/sony/pdx217

PRODUCT_PACKAGES += \
    Pdx217ViiiAudio_audioserver \
    Pdx217ViiiAudio_libaudioprocessing_so \
    Pdx217ViiiAudio_libaudioclient_so \
    Pdx217ViiiAudio_libaudioclient_aidl_conversion_so \
    Pdx217ViiiAudio_libaudioflinger_datapath_so \
    Pdx217ViiiAudio_libaudioflinger_fastpath_so \
    Pdx217ViiiAudio_libaudioflinger_timing_so \
    Pdx217ViiiAudio_libaudioflinger_utils_so \
    Pdx217ViiiAudio_libaudiopolicy_so \
    Pdx217ViiiAudio_libaudiopolicycomponents_so \
    Pdx217ViiiAudio_libaudiopolicyenginedefault_so \
    Pdx217ViiiAudio_libaudiopolicymanagerdefault_so \
    Pdx217ViiiAudio_libaudioutils_so \
    Pdx217ViiiAudio_libmedia_helper_so \
    Pdx217ViiiAudio_libeffectsconfig_so \
    Pdx217ViiiAudio_libsonydseeaudioresampler_so \
    Pdx217ViiiAudio_DseeLegacy

PRODUCT_COPY_FILES += \
    device/sony/pdx217/audio-viii/audioserver-viii.rc:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/init/pdx217-audioserver-viii.rc \
    device/sony/pdx217/audio-viii/audio_effects.xml:$(TARGET_COPY_OUT_ODM)/etc/audio_effects.xml \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/dsx_param_file.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/dsx_param_file.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaPCM48.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaPCM48.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaMP3_128.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaMP3_128.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaMP3_160.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaMP3_160.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaMP3_192.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaMP3_192.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaAAC64.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaAAC64.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaAAC128.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaAAC128.bin \
    vendor/sony/pdx217/audio-viii/stock/product/etc/parameter/DrangeparaAAC256.bin:$(TARGET_COPY_OUT_PRODUCT)/etc/parameter/DrangeparaAAC256.bin
