package org.pdx217.hlgtest;

import android.Manifest;
import android.app.Activity;
import android.content.pm.PackageManager;
import android.graphics.SurfaceTexture;
import android.hardware.camera2.CameraCaptureSession;
import android.hardware.camera2.CameraCharacteristics;
import android.hardware.camera2.CameraDevice;
import android.hardware.camera2.CameraManager;
import android.hardware.camera2.CaptureRequest;
import android.hardware.camera2.CaptureResult;
import android.hardware.camera2.TotalCaptureResult;
import android.hardware.camera2.params.DynamicRangeProfiles;
import android.hardware.camera2.params.OutputConfiguration;
import android.hardware.camera2.params.SessionConfiguration;
import android.media.MediaCodec;
import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaFormat;
import android.media.MediaMuxer;
import android.os.Bundle;
import android.os.Handler;
import android.os.HandlerThread;
import android.util.Log;
import android.util.Range;
import android.view.Surface;
import android.view.SurfaceHolder;
import android.view.SurfaceView;
import android.view.TextureView;
import android.view.WindowManager;
import android.widget.FrameLayout;
import android.widget.TextView;
import java.io.File;
import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.List;
import java.util.concurrent.Executor;

public final class RecordActivity extends Activity {
    private static final String TAG = "Pdx217HlgRecord";
    private HandlerThread thread;
    private Handler worker;
    private TextView status;
    private CameraDevice camera;
    private CameraCaptureSession session;
    private MediaCodec codec;
    private Surface encoderSurface;
    private Surface textureSurface;
    private volatile boolean stopping;
    private volatile boolean failed;
    private boolean started;
    private volatile long eosDeadline;
    private volatile boolean drained;
    private int width, height, previewWidth, previewHeight, seconds;
    private boolean pair, hdr, texture;
    private String cameraId,runId;
    private File output;
    private volatile int captures, hlgResults;
    private long firstSensor = -1, lastSensor = -1;

    private void message(String text) {
        Log.i(TAG,text);
        runOnUiThread(() -> { if (status != null) status.setText(text); });
    }

    @Override public void onCreate(Bundle state) {
        super.onCreate(state);
        getWindow().addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON);
        width = getIntent().getIntExtra("width",3840);
        height = getIntent().getIntExtra("height",2160);
        previewWidth = getIntent().getIntExtra("pw",height==1644 || width==2520?2520:1920);
        previewHeight = getIntent().getIntExtra("ph",1080);
        seconds = Math.max(3,Math.min(60,getIntent().getIntExtra("seconds",10)));
        pair = getIntent().getBooleanExtra("pair",true);
        texture = getIntent().getBooleanExtra("texture",false);
        hdr = getIntent().getBooleanExtra("hdr",true);
        runId = getIntent().getStringExtra("run_id");
        if (runId==null) runId="manual";
        cameraId = getIntent().getStringExtra("camera");
        if (cameraId == null) cameraId = "2";
        FrameLayout layout = new FrameLayout(this);
        status = new TextView(this);
        status.setTextColor(0xffffffff);
        status.setBackgroundColor(0x99000000);
        status.setText("Waiting for camera test");
        setContentView(layout);
        thread = new HandlerThread("pdx217-hlg-camera");
        thread.start();
        worker = new Handler(thread.getLooper());
        if (checkSelfPermission(Manifest.permission.CAMERA)!=PackageManager.PERMISSION_GRANTED) {
            message("FAIL: run="+runId+" CAMERA permission missing; install with adb install -g");
            return;
        }
        if (pair && texture) {
            TextureView view=new TextureView(this);
            view.setSurfaceTextureListener(new TextureView.SurfaceTextureListener() {
                public void onSurfaceTextureAvailable(SurfaceTexture t,int w,int h) {
                    t.setDefaultBufferSize(previewWidth,previewHeight);
                    textureSurface=new Surface(t);
                    worker.post(() -> start(textureSurface));
                }
                public void onSurfaceTextureSizeChanged(SurfaceTexture t,int w,int h) {
                    t.setDefaultBufferSize(previewWidth,previewHeight);
                }
                public boolean onSurfaceTextureDestroyed(SurfaceTexture t) {
                    if (worker!=null) worker.post(() -> stopRun("texture destroyed",true));
                    return true;
                }
                public void onSurfaceTextureUpdated(SurfaceTexture t) {}
            });
            layout.addView(view,new FrameLayout.LayoutParams(-1,-1));
        } else if (pair) {
            SurfaceView view = new SurfaceView(this);
            layout.addView(view,new FrameLayout.LayoutParams(-1,-1));
            view.getHolder().setFixedSize(previewWidth,previewHeight);
            view.getHolder().addCallback(new SurfaceHolder.Callback() {
                public void surfaceCreated(SurfaceHolder h) {}
                public void surfaceChanged(SurfaceHolder h,int format,int w,int he) {
                    if (w==previewWidth && he==previewHeight)
                        worker.post(() -> start(h.getSurface()));
                }
                public void surfaceDestroyed(SurfaceHolder h) {
                    if (worker!=null) worker.post(() -> stopRun("preview surface destroyed",true));
                }
            });
        } else {
            worker.post(() -> start(null));
        }
        layout.addView(status,new FrameLayout.LayoutParams(-1,-2));
        worker.postDelayed(() -> {
            if (!started) stopRun("preview surface was not created",true);
        },10000);
    }

    private void start(Surface preview) {
        if (started || stopping) return;
        started = true;
        try {
            CameraManager manager = getSystemService(CameraManager.class);
            message("START camera="+cameraId+" "+width+"x"+height+" pair="+pair+" hdr="+hdr
                    +" texture="+texture+" IDs="+Arrays.toString(manager.getCameraIdList()));
            CameraCharacteristics cc = manager.getCameraCharacteristics(cameraId);
            if (hdr) {
                DynamicRangeProfiles profiles = cc.get(CameraCharacteristics.REQUEST_AVAILABLE_DYNAMIC_RANGE_PROFILES);
                if (profiles == null || !profiles.getSupportedProfiles().contains(DynamicRangeProfiles.HLG10))
                    throw new IllegalStateException("HLG10 not exposed by camera characteristics");
            }
            createEncoder();
            File directory = getExternalFilesDir(null);
            if (directory == null) throw new IllegalStateException("External files directory unavailable");
            String name = (hdr?"hlg":"sdr")+"-"+width+"x"+height+"-"+System.currentTimeMillis()+".mp4";
            output = new File(directory,name);
            final MediaCodec activeCodec=codec;
            final File activeOutput=output;
            new Thread(() -> drain(activeCodec,activeOutput),"pdx217-hlg-drain").start();
            manager.openCamera(cameraId,new CameraDevice.StateCallback() {
                public void onOpened(CameraDevice c) {
                    if (stopping) { c.close(); return; }
                    camera=c;
                    createSession(preview);
                }
                public void onDisconnected(CameraDevice c) {
                    c.close();
                    stopRun("camera disconnected",true);
                }
                public void onError(CameraDevice c,int error) {
                    c.close();
                    stopRun("camera error="+error,true);
                }
            },worker);
            worker.postDelayed(() -> {
                if (!stopping && (session==null || captures==0))
                    stopRun("no capture results within timeout",true);
            },18000);
        } catch (Exception e) {
            Log.e(TAG,"Start failed",e);
            stopRun(e.toString(),true);
        }
    }

    private void createEncoder() throws Exception {
        MediaFormat format=MediaFormat.createVideoFormat(MediaFormat.MIMETYPE_VIDEO_HEVC,width,height);
        format.setInteger(MediaFormat.KEY_COLOR_FORMAT,MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface);
        format.setInteger(MediaFormat.KEY_BIT_RATE,width>=3840?45000000:18000000);
        format.setInteger(MediaFormat.KEY_FRAME_RATE,30);
        format.setInteger(MediaFormat.KEY_I_FRAME_INTERVAL,1);
        format.setInteger(MediaFormat.KEY_PROFILE,hdr?MediaCodecInfo.CodecProfileLevel.HEVCProfileMain10:
                MediaCodecInfo.CodecProfileLevel.HEVCProfileMain);
        format.setInteger(MediaFormat.KEY_COLOR_STANDARD,hdr?MediaFormat.COLOR_STANDARD_BT2020:
                MediaFormat.COLOR_STANDARD_BT709);
        format.setInteger(MediaFormat.KEY_COLOR_TRANSFER,hdr?MediaFormat.COLOR_TRANSFER_HLG:
                MediaFormat.COLOR_TRANSFER_SDR_VIDEO);
        format.setInteger(MediaFormat.KEY_COLOR_RANGE,MediaFormat.COLOR_RANGE_LIMITED);
        Exception last=null;
        for (MediaCodecInfo info:new MediaCodecList(MediaCodecList.ALL_CODECS).getCodecInfos()) {
            if (!info.isEncoder() || !info.isHardwareAccelerated() || info.isAlias()) continue;
            if (!Arrays.asList(info.getSupportedTypes()).contains(MediaFormat.MIMETYPE_VIDEO_HEVC)) continue;
            MediaCodec trial=null;
            Surface surface=null;
            try {
                trial=MediaCodec.createByCodecName(info.getName());
                trial.configure(format,null,null,MediaCodec.CONFIGURE_FLAG_ENCODE);
                surface=trial.createInputSurface();
                trial.start();
                codec=trial;
                encoderSurface=surface;
                message("Hardware encoder="+info.getName()+" input="+format);
                return;
            } catch (Exception e) {
                last=e;
                Log.w(TAG,"Encoder rejected: "+info.getName(),e);
                if (surface!=null) surface.release();
                if (trial!=null) try { trial.release(); } catch (Exception ignored) {}
            }
        }
        throw new IllegalStateException("No hardware HEVC encoder accepted the requested format",last);
    }

    private void createSession(Surface preview) {
        try {
            List<OutputConfiguration> outputs=new ArrayList<>();
            if (preview!=null) outputs.add(new OutputConfiguration(preview));
            outputs.add(new OutputConfiguration(encoderSurface));
            if (hdr) for (OutputConfiguration o:outputs) o.setDynamicRangeProfile(DynamicRangeProfiles.HLG10);
            CaptureRequest.Builder builder=camera.createCaptureRequest(CameraDevice.TEMPLATE_RECORD);
            if (preview!=null) builder.addTarget(preview);
            builder.addTarget(encoderSurface);
            builder.set(CaptureRequest.CONTROL_AE_TARGET_FPS_RANGE,new Range<>(30,30));
            final CaptureRequest request=builder.build();
            Executor executor=worker::post;
            SessionConfiguration config=new SessionConfiguration(SessionConfiguration.SESSION_REGULAR,
                    outputs,executor,new CameraCaptureSession.StateCallback() {
                public void onConfigured(CameraCaptureSession s) {
                    if (stopping) { s.close(); return; }
                    session=s;
                    try {
                        s.setRepeatingRequest(request,new CameraCaptureSession.CaptureCallback() {
                            @Override public void onCaptureCompleted(CameraCaptureSession sess,CaptureRequest req,
                                    TotalCaptureResult result) {
                                captures++;
                                Long timestamp=result.get(CaptureResult.SENSOR_TIMESTAMP);
                                if (timestamp!=null) {
                                    if (firstSensor<0) firstSensor=timestamp;
                                    lastSensor=timestamp;
                                }
                                if (hdr && sonyHlg(result)) hlgResults++;
                                if (captures==1) {
                                    message("CAPTURING camera="+cameraId+" hdr="+hdr);
                                    worker.postDelayed(() -> stopRun("duration complete",false),seconds*1000L);
                                }
                            }
                            @Override public void onCaptureFailed(CameraCaptureSession sess,CaptureRequest req,
                                    android.hardware.camera2.CaptureFailure failure) {
                                stopRun("capture failed reason="+failure.getReason(),true);
                            }
                        },worker);
                    } catch (Exception e) { stopRun(e.toString(),true); }
                }
                public void onConfigureFailed(CameraCaptureSession s) {
                    s.close();
                    stopRun("session configuration failed",true);
                }
            });
            // Record the query result separately; some legacy HALs cannot answer it.
            try {
                message("SESSION_QUERY supported="+camera.isSessionConfigurationSupported(config));
            } catch (Exception e) {
                Log.w(TAG,"SESSION_QUERY unavailable",e);
            }
            camera.createCaptureSession(config);
        } catch (Exception e) {
            Log.e(TAG,"Create session failed",e);
            stopRun(e.toString(),true);
        }
    }

    private static int vendorByte(Object value) {
        if (value instanceof Number) return ((Number)value).intValue()&0xff;
        if (value instanceof byte[] && ((byte[])value).length==1)
            return ((byte[])value)[0]&0xff;
        if (value instanceof int[] && ((int[])value).length==1)
            return ((int[])value)[0];
        return -1;
    }

    private boolean sonyHlg(TotalCaptureResult r) {
        int profile=-1,usecase=-1;
        for (CaptureResult.Key<?> key:r.getKeys()) {
            String name=key.getName();
            if (name.equals("com.sonymobile.control.cinemaProfile")) profile=vendorByte(r.get(key));
            if (name.equals("com.sonymobile.control.usecase")) usecase=vendorByte(r.get(key));
        }
        if (captures<=3) Log.i(TAG,"Sony metadata profile="+profile+" usecase="+usecase);
        return profile==9 && usecase==2;
    }

    private void stopRun(String reason,boolean error) {
        if (stopping) return;
        stopping=true;
        failed=error;
        if (firstSensor>=0 && lastSensor>firstSensor)
            Log.i(TAG,"CAPTURE count="+captures+" SonyHLG="+hlgResults+" sensorFPS="+
                    ((captures-1)*1e9/(lastSensor-firstSensor)));
        if (error) Log.e(TAG,"STOP: "+reason); else Log.i(TAG,"STOP: "+reason);
        if (session!=null) {
            try { session.stopRepeating(); } catch (Exception ignored) {}
            session.close();
            session=null;
        }
        if (camera!=null) { camera.close(); camera=null; }
        if (textureSurface!=null) { textureSurface.release(); textureSurface=null; }
        if (codec==null) {
            message("FAIL: run="+runId+" "+reason);
            return;
        }
        if (output==null) {
            try { codec.stop(); } catch (Exception ignored) {}
            codec.release();
            if (encoderSurface!=null) encoderSurface.release();
            message("FAIL: run="+runId+" "+reason);
            return;
        }
        worker.postDelayed(() -> {
            if (drained) return;
            eosDeadline=System.nanoTime()+10000000000L;
            try { codec.signalEndOfInputStream(); }
            catch (Exception e) { failed=true; Log.e(TAG,"EOS failed",e); }
        },500);
    }

    private void drain(MediaCodec active,File file) {
        boolean muxing=false, eos=false;
        int track=-1, frames=0;
        long firstPts=Long.MAX_VALUE,lastPts=Long.MIN_VALUE;
        MediaMuxer mux=null;
        try {
            mux=new MediaMuxer(file.getAbsolutePath(),MediaMuxer.OutputFormat.MUXER_OUTPUT_MPEG_4);
            MediaCodec.BufferInfo info=new MediaCodec.BufferInfo();
            while (!eos) {
                if (eosDeadline!=0 && System.nanoTime()>eosDeadline)
                    throw new IllegalStateException("Encoder EOS timeout");
                int index=active.dequeueOutputBuffer(info,100000);
                if (index==MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    MediaFormat actual=active.getOutputFormat();
                    message("ENCODED FORMAT "+actual);
                    track=mux.addTrack(actual);
                    mux.start();
                    muxing=true;
                } else if (index>=0) {
                    try {
                        if (info.size>0 && (info.flags&MediaCodec.BUFFER_FLAG_CODEC_CONFIG)==0) {
                            if (!muxing) throw new IllegalStateException("No encoder output format");
                            ByteBuffer bytes=active.getOutputBuffer(index);
                            if (bytes==null) throw new IllegalStateException("Missing encoded data");
                            bytes.position(info.offset);
                            bytes.limit(info.offset+info.size);
                            mux.writeSampleData(track,bytes,info);
                            frames++;
                            firstPts=Math.min(firstPts,info.presentationTimeUs);
                            lastPts=Math.max(lastPts,info.presentationTimeUs);
                        }
                        eos=(info.flags&MediaCodec.BUFFER_FLAG_END_OF_STREAM)!=0;
                    } finally { active.releaseOutputBuffer(index,false); }
                }
            }
        } catch (Exception e) {
            failed=true;
            Log.e(TAG,"Encode or mux failed",e);
            worker.post(() -> stopRun("encoder failure",true));
        } finally {
            if (mux!=null) {
                if (muxing) try { mux.stop(); } catch (Exception e) { failed=true; Log.e(TAG,"Mux stop",e); }
                mux.release();
            }
            drained=true;
            try { active.stop(); } catch (Exception e) { failed=true; }
            active.release();
            if (encoderSurface!=null) encoderSurface.release();
            final double fps=lastPts>firstPts?(frames-1)*1000000.0/(lastPts-firstPts):0.0;
            final boolean ok=!failed && eos && frames>=seconds*20 && file.length()>0 &&
                    (!hdr || hlgResults>0);
            message((ok?"PASS_RECORD":"FAIL_RECORD")+" run="+runId+" hdr="+hdr+" pair="+pair+
                    " capture="+captures+" SonyHLG="+hlgResults+" encoded="+frames+
                    " fps="+fps+" eos="+eos+" bytes="+file.length()+" path="+file.getAbsolutePath());
            if (thread!=null) thread.quitSafely();
        }
    }

    @Override protected void onDestroy() {
        if (worker!=null && !stopping) worker.post(() -> stopRun("activity destroyed",true));
        super.onDestroy();
    }
}
