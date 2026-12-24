# The fuzz targets, one a reader (tests/fuzz/FuzzReaders.cpp lists the same names, in this order; test_core's
# fuzzTargetsListedOnce checks the two lists agree).
set(MONTAGE_FUZZ_TARGETS
  project otio edl xml_timeline aaf avid_bin ale dawproject marker_list screenplay cfb zip xlsx presets review_notes
  subtitles scc mcc ttml stl ass dcst cube 3dl clf cdl amf fdl film_grain_table hdr10plus mlv mxf broadcast_mxf iamf
  bwf adm mp4_boxes imf dcp_security dpx psd dng_opcodes exr gain_map jxs aces_container gltf glb obj usd ply spz pdf
  svg lottie ograf payloads)
