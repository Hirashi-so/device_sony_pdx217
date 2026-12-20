import android.media.*;
import java.nio.ByteBuffer;
import java.io.FileOutputStream;

public class HdrCodecProbe {
    public static void main(String[] args) throws Exception {
        String input = args[0];
        int requested = Integer.decode(args[1]);
        String output = args[2];
        String decoder = null;

        for (MediaCodecInfo info :
                new MediaCodecList(MediaCodecList.ALL_CODECS)
                    .getCodecInfos()) {
            if (info.isEncoder() || info.isAlias()) continue;

            for (String type : info.getSupportedTypes()) {
                if (!type.equalsIgnoreCase("video/hevc")) continue;

                System.out.println("Decoder: " + info.getName());

                for (int color :
                        info.getCapabilitiesForType(type).colorFormats)
                    System.out.printf("  Color format: 0x%x%n", color);

                String name = info.getName();

                if (!name.endsWith(".secure") &&
                    (name.startsWith("c2.qti.") ||
                     name.startsWith("OMX.qcom."))) {
                    if (decoder == null) decoder = name;
                }
            }
        }

        if (decoder == null)
            throw new IllegalStateException("QTI decoder not found");

        MediaExtractor extractor = new MediaExtractor();
        extractor.setDataSource(input);
        extractor.selectTrack(0);

        MediaFormat format = extractor.getTrackFormat(0);

        if (requested != 0)
            format.setInteger(MediaFormat.KEY_COLOR_FORMAT, requested);

        System.out.println("Selected decoder: " + decoder);
        System.out.println("Requested format: " + format);

        MediaCodec codec = MediaCodec.createByCodecName(decoder);

        try {
            codec.configure(format, null, null, 0);
            codec.start();

            MediaCodec.BufferInfo info = new MediaCodec.BufferInfo();
            boolean eos = false;
            long deadline = System.nanoTime() + 10000000000L;

            while (System.nanoTime() < deadline) {
                if (!eos) {
                    int index = codec.dequeueInputBuffer(10000);

                    if (index >= 0) {
                        ByteBuffer b = codec.getInputBuffer(index);
                        b.clear();

                        int size = extractor.readSampleData(b, 0);

                        if (size < 0) {
                            codec.queueInputBuffer(index, 0, 0, 0,
                                MediaCodec.BUFFER_FLAG_END_OF_STREAM);
                            eos = true;
                        } else {
                            codec.queueInputBuffer(index, 0, size,
                                extractor.getSampleTime(), 0);
                            extractor.advance();
                        }
                    }
                }

                int index = codec.dequeueOutputBuffer(info, 10000);

                if (index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                    System.out.println("Output format: " +
                        codec.getOutputFormat());
                } else if (index >= 0) {
                    ByteBuffer b = codec.getOutputBuffer(index);

                    if (b != null && info.size > 0 &&
                        (info.flags & MediaCodec.BUFFER_FLAG_CODEC_CONFIG) == 0) {

                        MediaFormat frame = codec.getOutputFormat(index);
                        System.out.println("Frame format: " + frame);

                        if (frame.containsKey("image-data")) {
                            ByteBuffer m = frame.getByteBuffer("image-data")
                                .duplicate()
                                .order(java.nio.ByteOrder.LITTLE_ENDIAN);

                            if (m.remaining() == 104) {
                                int type = m.getInt();
                                int planes = m.getInt();
                                int width = m.getInt();
                                int height = m.getInt();
                                int bits = m.getInt();
                                int allocated = m.getInt();

                                System.out.printf(
                                    "Image type=%d planes=%d width=%d height=%d bitDepth=%d allocatedBits=%d%n",
                                    type, planes, width, height, bits, allocated);

                                for (int i = 0; i < Math.min(planes, 4); i++) {
                                    System.out.printf(
                                        "Plane %d: offset=%d colInc=%d rowInc=%d hSub=%d vSub=%d%n",
                                        i, m.getInt(), m.getInt(),
                                        m.getInt(), m.getInt(), m.getInt());
                                }
                            }
                        }

                        System.out.printf(
                            "Offset=%d size=%d capacity=%d PTS=%d%n",
                            info.offset, info.size, b.capacity(),
                            info.presentationTimeUs);

                        b.clear();
                        b.position(info.offset);
                        b.limit(info.offset + info.size);

                        byte[] data = new byte[info.size];
                        b.get(data);

                        try (FileOutputStream f =
                                new FileOutputStream(output)) {
                            f.write(data);
                        }

                        codec.releaseOutputBuffer(index, false);
                        System.out.println("Saved: " + output);
                        return;
                    }

                    codec.releaseOutputBuffer(index, false);
                }
            }

            System.out.println("FAIL: Decoder timeout");
        } finally {
            codec.release();
            extractor.release();
        }
    }
}
