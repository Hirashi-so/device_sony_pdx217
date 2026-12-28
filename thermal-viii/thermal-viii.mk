# SPDX-License-Identifier: Apache-2.0
# Keep the current standard Thermal HAL and the PRO-I hardware policy.
PRODUCT_PACKAGES += vendor.semc.hardware.aidlthermal-service vendor.semc.hardware.aidlthermal-V2-ndk

PRODUCT_COPY_FILES += \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/framework/com.sonymobile.thermal_engine.pdx217-compat.jar:$(TARGET_COPY_OUT_SYSTEM_EXT)/framework/com.sonymobile.thermal_engine.jar \
    vendor/sony/pdx217/thermal-viii/stock/system_ext/etc/permissions/com.sonymobile.thermal_engine.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/com.sonymobile.thermal_engine.xml

$(call inherit-product, device/sony/pdx217/thermal-viii/game.mk)

PRODUCT_PACKAGES += pdx217-input-boost-service
