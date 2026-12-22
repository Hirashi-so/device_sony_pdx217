PRODUCT_PACKAGES += \
    org.pdx217.dvs.audio \
    Pdx217SonyMediaVibration

PRODUCT_COPY_FILES += \
    device/sony/pdx217/dvs/org.pdx217.dvs.audio.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/org.pdx217.dvs.audio.xml \
    device/sony/pdx217/dvs/privapp-permissions-pdx217-dvs.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/privapp-permissions-pdx217-dvs.xml
