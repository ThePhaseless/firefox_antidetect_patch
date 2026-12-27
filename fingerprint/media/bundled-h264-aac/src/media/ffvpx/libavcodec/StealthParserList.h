// The H.264 and AAC entries of parser_list.c: off unless StealthConfigH264Aac.h sets them.
#if CONFIG_H264_PARSER
    &ff_h264_parser,
#endif
#if CONFIG_AAC_PARSER
    &ff_aac_parser,
#endif
