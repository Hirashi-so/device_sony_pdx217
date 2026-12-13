#
# Copyright (C) 2018 The LineageOS Project
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#      http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.
#

$(call inherit-product, $(SRC_TARGET_DIR)/product/core_64_bit.mk)
TARGET_SUPPORTS_OMX_SERVICE := false
$(call inherit-product, $(SRC_TARGET_DIR)/product/full_base_telephony.mk)

TARGET_BUILD_GAPPS := true

$(call inherit-product, $(LOCAL_PATH)/device.mk)
$(call inherit-product, vendor/yaap/config/common_full_phone.mk)

IS_PHONE := true

PRODUCT_NAME := yaap_pdx217
PRODUCT_DEVICE := pdx217
PRODUCT_MANUFACTURER := Sony
PRODUCT_BRAND := Sony
PRODUCT_MODEL := Xperia PRO-I

PRODUCT_GMS_CLIENTID_BASE := android-sonymobile

PRODUCT_BUILD_PROP_OVERRIDES += \
    BuildDesc="XQ-BE72-user 13 61.2.F.0.256 061002F000025603291599567 release-keys" \
    BuildFingerprint=Sony/XQ-BE72/XQ-BE72:13/61.2.F.0.256/061002F000025603291599567:user/release-keys \
    DeviceName=XQ-BE72 \
    DeviceProduct=XQ-BE72 \
    SystemDevice=XQ-BE72 \
    SystemName=XQ-BE72
