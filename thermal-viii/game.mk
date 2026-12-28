# SPDX-License-Identifier: Apache-2.0
PRODUCT_PACKAGES += \
    vendor.somc.hardware.perfagent-service.somc \
    vendor.somc.hardware.perfagent-V1-ndk \
    vendor.somc.hardware.aidlsuperstamina-service \
    vendor.somc.hardware.aidlsuperstamina-V1-ndk \
    Pdx217ViiiSemcPowerSaveModule \
    Pdx217ViiiSuperStamina \
    Pdx217ViiiThermalWarningUi \
    Pdx217ViiiSomcGameEnhancer \
    Pdx217ViiiSomcGameEnhancerAPI \
    Pdx217ViiiSomcGameEnhancerMonitor \
    Pdx217ViiiSomcGameEnhancerBrowser

PRODUCT_COPY_FILES += \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/permissions/com.sonyericsson.psm.sysmonservice.thermal.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonyericsson.psm.sysmonservice.thermal.xml \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/permissions/com.sonyericsson.psm.sysmonservice.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonyericsson.psm.sysmonservice.xml \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/permissions/com.sonymobile.superstamina.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonymobile.superstamina.xml \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/permissions/com.sonymobile.thermalwarningui.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonymobile.thermalwarningui.xml \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/sysconfig/config_com.sonymobile.superstamina.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/sysconfig/config_com.sonymobile.superstamina.xml \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/framework/com.sonyericsson.psm.sysmonservice.thermal_impl.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sonyericsson.psm.sysmonservice.thermal_impl.jar \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/permissions/com.sonymobile.gameenhancer.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/com.sonymobile.gameenhancer.xml \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/sysconfig/com.sonymobile.thermalwarningui.enable.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/com.sonymobile.thermalwarningui.enable.xml \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/sysconfig/config_com.sonymobile.gameenhancer.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/sysconfig/config_com.sonymobile.gameenhancer.xml \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/framework/com.sonymobile.gesdklibrary.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sonymobile.gesdklibrary.jar \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/permissions/com.sonymobile.gesdklibrary.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonymobile.gesdklibrary.xml \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/asl/com.sonymobile.gameenhancer.monitor.data.safety.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/asl/com.sonymobile.gameenhancer.monitor.data.safety.xml \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/asl/com.sonymobile.gameenhancer.api.data.safety.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/asl/com.sonymobile.gameenhancer.api.data.safety.xml \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/asl/com.sonymobile.gameenhancer.browser.data.safety.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/asl/com.sonymobile.gameenhancer.browser.data.safety.xml \
    vendor/sony/pdx217/thermal-viii/stock/product/etc/asl/com.sonymobile.gameenhancer.data.safety.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/asl/com.sonymobile.gameenhancer.data.safety.xml \
    device/sony/pdx217/thermal-viii/configs/config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/perfagent/config.xml \
    device/sony/pdx217/thermal-viii/configs/multicoreoptimizer/config_general.xml:$(TARGET_COPY_OUT_VENDOR)/etc/perfagent/multicoreoptimizer/config_general.xml \
    device/sony/pdx217/thermal-viii/configs/multicoreoptimizer/config.xml:$(TARGET_COPY_OUT_VENDOR)/etc/perfagent/multicoreoptimizer/config.xml

PRODUCT_VENDOR_PROPERTIES += vendor.perfagent.product.name=pdx217

$(call inherit-product, device/sony/pdx217/thermal-viii/power.mk)
