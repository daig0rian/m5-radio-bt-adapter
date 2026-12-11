idf_component_register(
    SRCS
        "main.cpp"
        "a2dp_src.cpp"
        "app_state.cpp"
        "audio_path.cpp"
        "bt_ag.cpp"
        "bt_diag.c"
        "bt_sc_guard.c"
        "msbc_plc.c"
        "pcm_ring.cpp"
        "radio_mode.cpp"
        "settings.cpp"
        "sound.cpp"
        "ui.cpp"
        # コーデックの共通の層（codec.h）の実装は、使うコーデックの 1 つだけを入れる
        "codec_wm8731.cpp"
        "wm8731.cpp"
        "codec_link.cpp"
        "clock_probe.cpp"
        "i2c_phase.cpp"
    INCLUDE_DIRS "."
)

# bt_sc_guard.c・bt_diag.c・msbc_plc.c: Bluedroid の関数をリンク時に差し替える。Bluedroid の内部の型を使うので、
# この 3 つのファイルだけに内部のインクルードを通す
set(bt_dir "${IDF_PATH}/components/bt")
set(bluedroid_dir "${bt_dir}/host/bluedroid")
set_source_files_properties(bt_sc_guard.c bt_diag.c msbc_plc.c PROPERTIES INCLUDE_DIRECTORIES
    "${bt_dir}/common/include;${bt_dir}/common/osi/include;${bluedroid_dir}/common/include;${bluedroid_dir}/stack/include;${bluedroid_dir}/stack/btm/include;${bluedroid_dir}/device/include;${bluedroid_dir}/hci/include;${bluedroid_dir}/external/sbc/decoder/include;${bluedroid_dir}/external/sbc/plc/include")
target_link_libraries(${COMPONENT_LIB} INTERFACE
    "-Wl,--wrap=OI_CODEC_SBC_DecodeFrame"
    "-u __wrap_OI_CODEC_SBC_DecodeFrame"
    "-Wl,--wrap=bta_ag_sco_co_open"
    "-u __wrap_bta_ag_sco_co_open"
    "-Wl,--wrap=btm_sec_set_peer_sec_caps"
    "-u __wrap_btm_sec_set_peer_sec_caps"
    "-Wl,--wrap=btm_acl_role_changed"
    "-u __wrap_btm_acl_role_changed"
    "-Wl,--wrap=esp_vhci_host_send_packet"
    "-u __wrap_esp_vhci_host_send_packet"
    "-Wl,--wrap=esp_vhci_host_register_callback"
    "-u __wrap_esp_vhci_host_register_callback")
