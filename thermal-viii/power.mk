PRODUCT_PACKAGES += Pdx217SonyCharger Pdx217ViiiStaminaLevel Pdx217ProiBatteryCare Pdx217Care_libMiscTAApi_sony Pdx217Care_libMiscTaWrapper Pdx217Care_vendor_somc_hardware_miscta_1_0
PRODUCT_COPY_FILES += device/sony/pdx217/thermal-viii/power-privapp.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/pdx217-power-privapp.xml \
    vendor/sony/pdx217/thermal-viii/power/com.sonymobile.miscta_impl.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sonymobile.miscta_impl.jar \
    device/sony/pdx217/thermal-viii/power-miscta.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/pdx217-power-miscta.xml
DEVICE_PACKAGE_OVERLAYS += device/sony/pdx217/thermal-viii/power-overlay
