// The H.264 and AAC entries of codec_list.c: off unless StealthConfigH264Aac.h sets them.
#if CONFIG_H264_DECODER
    &ff_h264_decoder,
#endif
#if CONFIG_AAC_DECODER
    &ff_aac_decoder,
#endif
