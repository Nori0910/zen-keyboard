if(CONFIG_SHIELD_ZEN_LEFT OR CONFIG_SHIELD_ZEN_RIGHT)
  zephyr_library()
  zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/include)
  zephyr_include_directories(${CMAKE_CURRENT_SOURCE_DIR}/drivers/iqs7211e/include)
  # zmk/app's own include dir (drivers/input_processor.h, zmk/*.h, ...) isn't
  # inherited automatically by out-of-tree modules.
  zephyr_include_directories(${APPLICATION_SOURCE_DIR}/include)
  # V11: exit AML before event listeners and enforce the press snapshot.
  # Both patches are mandatory for a central build; the C driver references
  # their marker symbols so an unpatched compiled dependency fails to link.
  if(NOT CONFIG_ZMK_SPLIT OR CONFIG_ZMK_SPLIT_ROLE_CENTRAL)
    set(zen_keymap_source "${APPLICATION_SOURCE_DIR}/src/keymap.c")
    file(READ "${zen_keymap_source}" zen_keymap_text)
    set(zen_old_hook "        extern void zen_aml_before_keymap_press(uint32_t position, int64_t timestamp);\n        zen_aml_before_keymap_press(position, timestamp);\n")
    string(REPLACE "${zen_old_hook}" "" zen_keymap_text "${zen_keymap_text}")
    set(zen_snapshot "        zmk_keymap_active_behavior_layer[position] = _zmk_keymap_layer_state;")
    set(zen_snapshot_v11 "        extern zmk_keymap_layers_state_t zen_aml_v11_press_layer_state(uint32_t position, int64_t timestamp);\n        zmk_keymap_active_behavior_layer[position] = zen_aml_v11_press_layer_state(position, timestamp);")
    string(FIND "${zen_keymap_text}" "${zen_snapshot_v11}" zen_found)
    if(zen_found EQUAL -1)
      string(FIND "${zen_keymap_text}" "${zen_snapshot}" zen_found)
      if(zen_found EQUAL -1)
        message(FATAL_ERROR "ZEN V11: unsupported keymap.c (press snapshot missing)")
      endif()
      string(REPLACE "${zen_snapshot}" "${zen_snapshot_v11}" zen_keymap_text "${zen_keymap_text}")
    endif()
    string(FIND "${zen_keymap_text}" "void zen_aml_v11_keymap_patch_present(void)" zen_found)
    if(zen_found EQUAL -1)
      string(APPEND zen_keymap_text "\nvoid zen_aml_v11_keymap_patch_present(void) {}\n")
    endif()
    file(WRITE "${zen_keymap_source}" "${zen_keymap_text}")

    set(zen_event_source "${APPLICATION_SOURCE_DIR}/src/event_manager.c")
    file(READ "${zen_event_source}" zen_event_text)
    set(zen_raise "int zmk_event_manager_raise(zmk_event_t *event) { return zmk_event_manager_handle_from(event, 0); }")
    set(zen_raise_v11 "int zmk_event_manager_raise(zmk_event_t *event) {\n#if !IS_ENABLED(CONFIG_ZMK_SPLIT) || IS_ENABLED(CONFIG_ZMK_SPLIT_ROLE_CENTRAL)\n    extern void zen_aml_v11_before_event(const zmk_event_t *event);\n    zen_aml_v11_before_event(event);\n#endif\n    return zmk_event_manager_handle_from(event, 0);\n}")
    string(FIND "${zen_event_text}" "${zen_raise_v11}" zen_found)
    if(zen_found EQUAL -1)
      string(FIND "${zen_event_text}" "${zen_raise}" zen_found)
      if(zen_found EQUAL -1)
        message(FATAL_ERROR "ZEN V11: unsupported event_manager.c (raise entry missing)")
      endif()
      string(REPLACE "${zen_raise}" "${zen_raise_v11}" zen_event_text "${zen_event_text}")
    endif()
    string(FIND "${zen_event_text}" "void zen_aml_v11_event_patch_present(void)" zen_found)
    if(zen_found EQUAL -1)
      string(APPEND zen_event_text "\nvoid zen_aml_v11_event_patch_present(void) {}\n")
    endif()
    file(WRITE "${zen_event_source}" "${zen_event_text}")
    message(STATUS "ZEN V11: early event and press snapshot hooks enabled")
  endif()
  zephyr_library_sources(src/board.c src/mini_trackpad_init_reg.c src/zen_pointer_settings.c src/zen_config_codec.c
                         src/zen_pointer_rotate.c
                         drivers/zen_input_processor/src/zen_input_processor_live_scale.c
                         drivers/zen_input_processor/src/zen_input_processor_auto_mouse.c)
  # Both halves: Zephyr's default fatal handler spins forever with interrupts
  # locked and there's no watchdog, so a faulting half stays dead until someone
  # cycles its power switch. See the comment at the top of the file.
  zephyr_library_sources(src/zen_fault_recovery.c)
  # See Kconfig: central-or-standalone only, and never alongside ZMK Studio,
  # which listens on the same UART.
  zephyr_library_sources_ifdef(CONFIG_ZEN_CONFIG_BRIDGE src/zen_config_serial_bridge.c)
  # Prototype, off in shipped firmware. See docs/runtime-combo-prototype.md.
  zephyr_library_sources_ifdef(CONFIG_ZEN_RUNTIME_COMBO src/zen_combo_settings.c)
  zephyr_library_sources_ifdef(CONFIG_ZEN_RUNTIME_MACRO src/zen_macro.c)
  zephyr_library_sources_ifdef(CONFIG_PMW3610_ALT drivers/pmw3610_alt/src/pmw3610.c)
  zephyr_library_sources_ifdef(CONFIG_IQS7211E drivers/iqs7211e/src/iqs7211e.c drivers/iqs7211e/src/iqs7211e_reg.c)
  # Only built by a target that selects the zen-lcd-status snippet. The LCD is
  # an optional build, not part of what ships -- see docs/lcd-build.md.
  zephyr_library_sources_ifdef(CONFIG_ZEN_LCD_STATUS_SCREEN
    src/zen_lcd_status_screen.c
    src/zen_dot_fonts.c
    src/zen_font_unscii_8x16.c
  )
endif()
