PRODUCT_PACKAGES += \
    Pdx217SonyPhotoPro \
    Pdx217SonyCinemaPro \
    Pdx217SonyVideoPro \
    Pdx217SonyCamera \
    Pdx217SonyCameraCommon \
    Pdx217SonyCameraCommonPermission \
    Pdx217SonyCameraAddonPermission

PRODUCT_COPY_FILES += \
    vendor/sony/pdx217/camera/com.sony.device.jar:$(TARGET_COPY_OUT_SYSTEM)/framework/com.sony.device.jar \
    device/sony/pdx217/camera/permissions/com.sony.device.xml:$(TARGET_COPY_OUT_SYSTEM)/etc/permissions/com.sony.device.xml \
    device/sony/pdx217/camera/permissions/com.sonymobile.photopro.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/com.sonymobile.photopro.xml \
    device/sony/pdx217/camera/permissions/jp.co.sony.mc.cameraapp.xml:$(TARGET_COPY_OUT_PRODUCT)/etc/permissions/jp.co.sony.mc.cameraapp.xml

# Sony camera provider compatibility
PRODUCT_PACKAGES += \
    libpdx217_camera_compat

PRODUCT_COPY_FILES += \
    device/sony/pdx217/camera/compat/init.pdx217-camera-compat.rc:$(TARGET_COPY_OUT_ODM)/etc/init/init.pdx217-camera-compat.rc

PRODUCT_PACKAGES += pdx217_sony_camera_provider

PRODUCT_PACKAGES += Pdx217CameraKeyHandler

PRODUCT_PACKAGES += Pdx217CameraKeySettings

PRODUCT_COPY_FILES += \
    device/sony/pdx217/camera/keysettings/privapp-permissions-pdx217-camera-key.xml:$(TARGET_COPY_OUT_SYSTEM_EXT)/etc/permissions/privapp-permissions-pdx217-camera-key.xml
