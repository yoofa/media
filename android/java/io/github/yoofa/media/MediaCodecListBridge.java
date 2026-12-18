// Copyright (C) 2026 youfa.song <vsyfar@gmail.com>

package io.github.yoofa.media;

import android.media.MediaCodecInfo;
import android.media.MediaCodecList;
import android.media.MediaCrypto;
import android.media.MediaCryptoException;
import android.media.MediaFormat;
import android.os.Build;

import org.jni_zero.CalledByNative;
import org.jni_zero.JniType;

import java.nio.ByteBuffer;
import java.util.ArrayList;
import java.util.UUID;

public final class MediaCodecListBridge {
    private static final MediaCodecList CODEC_LIST = new MediaCodecList(MediaCodecList.ALL_CODECS);

    private MediaCodecListBridge() {}

    @CalledByNative
    private static boolean requiresSecureDecoder(
            @JniType("std::vector<uint8_t>") byte[] scheme,
            @JniType("std::vector<uint8_t>") byte[] session,
            @JniType("std::string") String mime) {
        ByteBuffer bytes = ByteBuffer.wrap(scheme);
        try {
            MediaCrypto crypto =
                    new MediaCrypto(new UUID(bytes.getLong(), bytes.getLong()), session);
            try {
                return crypto.requiresSecureDecoderComponent(mime);
            } finally {
                crypto.release();
            }
        } catch (MediaCryptoException | RuntimeException e) {
            return true;
        }
    }

    @CalledByNative
    private static @JniType("std::vector<std::string>") String[] findMatchingCodecs(
            @JniType("std::string") String mime,
            @JniType("std::vector<std::string>") String[] keys,
            @JniType("std::vector<int32_t>") int[] values,
            boolean encoder) {
        MediaFormat format = new MediaFormat();
        format.setString(MediaFormat.KEY_MIME, mime);
        for (int i = 0; i < keys.length; ++i) {
            format.setInteger(keys[i], values[i]);
        }

        ArrayList<String> result = new ArrayList<>();
        for (MediaCodecInfo codec : CODEC_LIST.getCodecInfos()) {
            if (codec.isEncoder() != encoder || (Build.VERSION.SDK_INT >= 29 && codec.isAlias())) {
                continue;
            }
            try {
                MediaCodecInfo.CodecCapabilities caps = codec.getCapabilitiesForType(mime);
                if (caps.isFormatSupported(format)) {
                    result.add(codec.getName());
                }
            } catch (IllegalArgumentException ignored) {
                // This codec does not support the requested media type.
            }
        }
        return result.toArray(new String[0]);
    }

    // Returns five fields per codec/MIME pair for the native CodecInfo list.
    @CalledByNative
    private static @JniType("std::vector<std::string>") String[] getCodecInfos() {
        ArrayList<String> result = new ArrayList<>();
        for (MediaCodecInfo codec : CODEC_LIST.getCodecInfos()) {
            if (Build.VERSION.SDK_INT >= 29 && codec.isAlias()) {
                continue;
            }
            for (String mime : codec.getSupportedTypes()) {
                boolean requiresSecure =
                        !codec.isEncoder()
                                && codec.getCapabilitiesForType(mime)
                                        .isFeatureRequired(
                                                MediaCodecInfo.CodecCapabilities
                                                        .FEATURE_SecurePlayback);
                result.add(codec.getName());
                result.add(mime);
                result.add(codec.isEncoder() ? "1" : "0");
                result.add(
                        Build.VERSION.SDK_INT >= 29 && codec.isHardwareAccelerated() ? "1" : "0");
                result.add(requiresSecure ? "1" : "0");
            }
        }
        return result.toArray(new String[0]);
    }
}
