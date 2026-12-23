PRODUCT_PACKAGES += \
    Pdx217VDisplayBooster \
    Pdx217VColorGamut \
    Pdx217VDisplayModeProvider \
    Pdx217VDisplayOverlay \
    Pdx217ProiSwiqiService \
    Pdx217VWhiteBalance \
    Pdx217VWhiteBalanceTheme \
    Pdx217VColorGamutTheme \
    Pdx217DisplayService

PRODUCT_SYSTEM_SERVER_JARS_EXTRA += system_ext:Pdx217DisplayService

PRODUCT_COPY_FILES += \
    vendor/sony/pdx217/display-v/com.sonymobile.sysuiextension_impl.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sonymobile.sysuiextension_impl.jar \
    vendor/sony/pdx217/display-v/com.sonymobile.sysuiextension.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonymobile.sysuiextension.xml \
    device/sony/pdx217/display-v/privapp-permissions-pdx217-display.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/privapp-permissions-pdx217-display.xml

PRODUCT_SYSTEM_EXT_PROPERTIES += \
    ro.sys.colorgamut.supported=true \
    ro.service.xrfm.supported=true \
    persist.sony.colorgamut.mode=1 \
    persist.sony.automaster.mode=true \
    persist.sony.colorgamut.current.mode=1 \
    persist.service.xrfm.mode=1 \
    persist.sony.display.dynamic_tone_mapping.mode=false

DEVICE_PACKAGE_OVERLAYS += device/sony/pdx217/display-v/settings-overlay

PRODUCT_ENFORCE_RRO_EXCLUDED_OVERLAYS += device/sony/pdx217/display-v/settings-overlay
