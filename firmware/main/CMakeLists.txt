idf_component_register(
    SRCS
        "main.cpp"
        # コーデックの共通の層（codec.h）の実装は、使うコーデックの 1 つだけを入れる
        "codec_wm8731.cpp"
        "wm8731.cpp"
        "codec_link.cpp"
        "clock_probe.cpp"
    INCLUDE_DIRS "."
)
