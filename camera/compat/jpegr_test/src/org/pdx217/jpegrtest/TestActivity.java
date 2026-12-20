package org.pdx217.jpegrtest;

import android.app.Activity;
import android.graphics.Bitmap;
import android.graphics.BitmapFactory;
import android.graphics.ImageFormat;
import android.hardware.HardwareBuffer;
import android.hardware.camera2.*;
import android.hardware.camera2.params.StreamConfigurationMap;
import android.media.Image;
import android.media.ImageReader;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.util.Size;
import android.view.Surface;
import android.widget.TextView;
import java.io.File;
import java.io.FileOutputStream;
import java.nio.ByteBuffer;
import java.util.Arrays;

public final class TestActivity extends Activity {
    private static final String TAG="Pdx217JpegRTest";
    private HandlerThread thread;
    private Handler handler;
    private CameraDevice device;
    private CameraCaptureSession session;
    private ImageReader preview, yuv, jpeg;
    private int width, height, frames, captured;
    private boolean ended;
    private boolean hdr;
    private TextView text;

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        text=new TextView(this);text.setText("Point the camera at a contrasty scene.");
        setContentView(text);
        width=getIntent().getIntExtra("width",640);
        height=getIntent().getIntExtra("height",480);
        frames=Math.max(1,Math.min(5,getIntent().getIntExtra("frames",2)));
        hdr=getIntent().getBooleanExtra("hdr",true);
        thread=new HandlerThread("JPEG_R test");thread.start();handler=new Handler(thread.getLooper());
        handler.post(this::open);
        handler.postDelayed(()->stop(false,"timeout"),45000);
    }

    private void open() {
        try {
            CameraManager manager=getSystemService(CameraManager.class);
            CameraCharacteristics chars=manager.getCameraCharacteristics("0");
            StreamConfigurationMap map=chars.get(CameraCharacteristics.SCALER_STREAM_CONFIGURATION_MAP);
            int format=hdr?ImageFormat.JPEG_R:ImageFormat.JPEG;
            Size[] sizes=map.getOutputSizes(format);
            Log.i(TAG,"format="+format+" advertised sizes="+Arrays.toString(sizes));
            if(sizes==null||!Arrays.asList(sizes).contains(new Size(width,height))) {
                stop(false,"requested output not advertised");return;
            }
            preview=ImageReader.newInstance(1920,1440,ImageFormat.PRIVATE,4,
                    HardwareBuffer.USAGE_GPU_SAMPLED_IMAGE);
            yuv=ImageReader.newInstance(960,720,ImageFormat.YUV_420_888,4);
            jpeg=ImageReader.newInstance(width,height,format,2);
            preview.setOnImageAvailableListener(TestActivity::drain,handler);
            yuv.setOnImageAvailableListener(TestActivity::drain,handler);
            jpeg.setOnImageAvailableListener(this::save,handler);
            manager.openCamera("0",new CameraDevice.StateCallback() {
                @Override public void onOpened(CameraDevice camera) {
                    device=camera;
                    try {
                        device.createCaptureSession(Arrays.asList(preview.getSurface(),yuv.getSurface(),
                                jpeg.getSurface()),new CameraCaptureSession.StateCallback() {
                            @Override public void onConfigured(CameraCaptureSession configured) {
                                session=configured;startPreview();
                            }
                            @Override public void onConfigureFailed(CameraCaptureSession failed) {
                                stop(false,"session configuration failed");
                            }
                        },handler);
                    } catch(Exception e){stop(false,e.toString());}
                }
                @Override public void onDisconnected(CameraDevice camera){camera.close();stop(false,"disconnected");}
                @Override public void onError(CameraDevice camera,int error){camera.close();stop(false,"camera error "+error);}
            },handler);
        } catch(Exception e){stop(false,e.toString());}
    }
    private static void drain(ImageReader reader) {
        try(Image image=reader.acquireLatestImage()){}
    }
    private void startPreview() {
        try {
            CaptureRequest.Builder builder=device.createCaptureRequest(CameraDevice.TEMPLATE_PREVIEW);
            builder.addTarget(preview.getSurface());builder.addTarget(yuv.getSurface());
            session.setRepeatingRequest(builder.build(),null,handler);
            Log.i(TAG,"configured "+width+"x"+height+" hdr="+hdr);
            handler.postDelayed(this::capture,1800);
        } catch(Exception e){stop(false,e.toString());}
    }
    private void capture() {
        if(ended)return;
        try {
            CaptureRequest.Builder builder=device.createCaptureRequest(CameraDevice.TEMPLATE_STILL_CAPTURE);
            builder.addTarget(jpeg.getSurface());builder.addTarget(preview.getSurface());
            builder.addTarget(yuv.getSurface());
            builder.set(CaptureRequest.JPEG_ORIENTATION,0);
            session.capture(builder.build(),new CameraCaptureSession.CaptureCallback() {
                @Override public void onCaptureFailed(CameraCaptureSession s,CaptureRequest r,CaptureFailure fail) {
                    stop(false,"capture failed reason="+fail.getReason()+" frame="+fail.getFrameNumber());
                }
                @Override public void onCaptureBufferLost(CameraCaptureSession s,CaptureRequest r,Surface target,long frame) {
                    if(target==jpeg.getSurface())stop(false,"JPEG buffer lost "+frame);
                }
            },handler);
        } catch(Exception e){stop(false,e.toString());}
    }
    private void save(ImageReader reader) {
        if(ended){drain(reader);return;}
        try(Image image=reader.acquireNextImage()) {
            if(image==null)return;
            ByteBuffer buffer=image.getPlanes()[0].getBuffer();
            byte[] bytes=new byte[buffer.remaining()];buffer.get(bytes);
            Bitmap decoded=BitmapFactory.decodeByteArray(bytes,0,bytes.length);
            if(decoded==null){stop(false,"decode failed");return;}
            boolean gain=decoded.hasGainmap();
            Log.i(TAG,"decoded width="+decoded.getWidth()+" height="+decoded.getHeight()+
                    " gainmap="+gain+" bytes="+bytes.length+" timestamp="+image.getTimestamp());
            if(decoded.getWidth()!=width||decoded.getHeight()!=height||hdr!=gain) {
                decoded.recycle();stop(false,"unexpected decoded image");return;
            }
            decoded.recycle();
            File output=new File(getFilesDir(),(hdr?"jpegr":"jpeg")+"-"+width+"-"+captured+".jpg");
            try(FileOutputStream stream=new FileOutputStream(output)){stream.write(bytes);}
            if(++captured>=frames)stop(true,"decoded "+captured+" images");
            else handler.postDelayed(this::capture,300);
        } catch(Exception e){stop(false,e.toString());}
    }
    private void stop(boolean pass,String reason) {
        if(ended)return;ended=true;
        String message=(pass?"PASS: ":"FAIL: ")+reason;
        Log.i(TAG,message);
        if(session!=null){session.close();session=null;}
        if(device!=null){device.close();device=null;}
        if(preview!=null)preview.close();if(yuv!=null)yuv.close();if(jpeg!=null)jpeg.close();
        runOnUiThread(()->text.setText(message));
    }
    @Override public void onDestroy() {
        if(handler!=null)handler.post(()->{stop(false,"activity closed");thread.quitSafely();});
        super.onDestroy();
    }
}
