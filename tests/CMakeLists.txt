# Pure-logic unit tests -- no game, no minhook, no linking against mgmp.dll.
# Each covers a piece of the mod that can only otherwise be exercised in-game
# (a live desync, an AstroZombie fight), so the branch logic gets tested here
# and the in-game run is left to prove only the parts that need a game. See
# the header comment in each .cpp for which hook/wire-format it pins.

add_executable(test_menu_flow test_menu_flow.cpp)
target_include_directories(test_menu_flow PRIVATE ${CMAKE_SOURCE_DIR}/src/ui)
add_test(NAME test_menu_flow COMMAND test_menu_flow)

set(imgui_dir ${CMAKE_SOURCE_DIR}/third_party/imgui)
set(menu_imgui ${imgui_dir}/imgui.cpp ${imgui_dir}/imgui_draw.cpp
    ${imgui_dir}/imgui_tables.cpp ${imgui_dir}/imgui_widgets.cpp)
add_library(menu_test_imgui STATIC ${menu_imgui})
target_compile_definitions(menu_test_imgui PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
add_executable(test_menu_skin test_menu_skin.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/mgmp_menu_skin.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/mgmp_menu_lobby.cpp ${menu_imgui})
# Only this target intercepts item rectangles through Dear ImGui's test hooks.
target_compile_definitions(test_menu_skin PRIVATE IMGUI_ENABLE_TEST_ENGINE)
add_executable(test_menu_navigation test_menu_navigation.cpp ${CMAKE_SOURCE_DIR}/src/ui/mgmp_menu.cpp)
add_executable(test_menu_rewards test_menu_rewards.cpp ${CMAKE_SOURCE_DIR}/src/ui/mgmp_menu_rewards.cpp)
target_link_libraries(test_menu_navigation PRIVATE menu_test_imgui)
target_link_libraries(test_menu_rewards PRIVATE menu_test_imgui)
add_executable(test_menu_inspect test_menu_inspect.cpp
    ${CMAKE_SOURCE_DIR}/src/ui/mgmp_menu_skin.cpp ${CMAKE_SOURCE_DIR}/src/ui/mgmp_menu_inspect.cpp)
target_link_libraries(test_menu_inspect PRIVATE menu_test_imgui mgmp_expedition)
foreach(t test_menu_skin test_menu_navigation test_menu_rewards test_menu_inspect)
    target_include_directories(${t} PRIVATE ${imgui_dir}
        ${CMAKE_SOURCE_DIR}/src/core ${CMAKE_SOURCE_DIR}/src/ui ${CMAKE_SOURCE_DIR}/src/net
        ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/src/determinism ${CMAKE_SOURCE_DIR}/third_party)
    target_compile_options(${t} PRIVATE /utf-8)
    target_compile_definitions(${t} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _CRT_SECURE_NO_WARNINGS)
    target_link_libraries(${t} PRIVATE user32 gdi32 imm32)
    add_test(NAME ${t} COMMAND ${t})
endforeach()

add_executable(test_update test_update.cpp)
target_link_libraries(test_update PRIVATE mgmp_update)
add_test(NAME test_update COMMAND test_update)

add_executable(test_proto test_proto.cpp)
target_include_directories(test_proto PRIVATE ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_proto COMMAND test_proto)

add_executable(test_nodehash test_nodehash.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_nodehash.cpp
    ${CMAKE_SOURCE_DIR}/src/core/mgmp_mem.cpp)
target_include_directories(test_nodehash PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core ${CMAKE_SOURCE_DIR}/src/net
    ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/src/determinism)
target_compile_definitions(test_nodehash PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
add_test(NAME test_nodehash COMMAND test_nodehash)

add_executable(test_house_net test_house_net.cpp ${CMAKE_SOURCE_DIR}/src/net/mgmp_net.cpp
    ${CMAKE_SOURCE_DIR}/src/net/mgmp_steam.cpp)
target_include_directories(test_house_net PRIVATE
    ${CMAKE_SOURCE_DIR}/src/net ${CMAKE_SOURCE_DIR}/src/core)
target_compile_definitions(test_house_net PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_house_net PRIVATE ws2_32)
add_test(NAME test_house_net COMMAND test_house_net)

add_executable(test_admission test_admission.cpp ${CMAKE_SOURCE_DIR}/src/net/mgmp_net.cpp
    ${CMAKE_SOURCE_DIR}/src/net/mgmp_steam.cpp)
target_include_directories(test_admission PRIVATE
    ${CMAKE_SOURCE_DIR}/src/net ${CMAKE_SOURCE_DIR}/src/core)
target_compile_definitions(test_admission PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_admission PRIVATE ws2_32)
add_test(NAME test_admission COMMAND test_admission)
set_tests_properties(test_admission PROPERTIES TIMEOUT 20)

add_executable(test_steam test_steam.cpp
    ${CMAKE_SOURCE_DIR}/src/net/mgmp_net.cpp
    ${CMAKE_SOURCE_DIR}/src/net/mgmp_steam.cpp)
target_include_directories(test_steam PRIVATE
    ${CMAKE_SOURCE_DIR}/src/net ${CMAKE_SOURCE_DIR}/src/core)
target_compile_definitions(test_steam PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX MGMP_STEAM_TEST)
add_test(NAME test_steam COMMAND test_steam)

add_executable(test_room test_room.cpp)
target_include_directories(test_room PRIVATE ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_room COMMAND test_room)

add_executable(test_expedition test_expedition.cpp expedition_replay.cpp)
target_compile_definitions(test_expedition PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_expedition PRIVATE mgmp_expedition)
add_test(NAME test_expedition COMMAND test_expedition)

add_executable(test_preflight test_preflight.cpp)
target_compile_definitions(test_preflight PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(test_preflight PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(test_preflight PRIVATE mgmp_expedition bcrypt advapi32 user32 shell32)
add_test(NAME test_preflight COMMAND test_preflight)

add_executable(test_item_text test_item_text.cpp)
target_compile_options(test_item_text PRIVATE /utf-8)
target_include_directories(test_item_text PRIVATE ${CMAKE_SOURCE_DIR}/src/ui)
add_test(NAME test_item_text COMMAND test_item_text)

add_executable(test_route_label test_route_label.cpp ${CMAKE_SOURCE_DIR}/src/core/mgmp_gpak.cpp)
target_compile_options(test_route_label PRIVATE /utf-8)
target_compile_definitions(test_route_label PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(test_route_label PRIVATE ${CMAKE_SOURCE_DIR}/src/ui ${CMAKE_SOURCE_DIR}/src/core)
add_test(NAME test_route_label COMMAND test_route_label)

add_executable(test_route_agreement test_route_agreement.cpp)
target_include_directories(test_route_agreement PRIVATE ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_route_agreement COMMAND test_route_agreement)

add_executable(test_partner_view test_partner_view.cpp)
target_compile_definitions(test_partner_view PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_include_directories(test_partner_view PRIVATE ${CMAKE_SOURCE_DIR}/src/ui)
target_link_libraries(test_partner_view PRIVATE mgmp_expedition)
add_test(NAME test_partner_view COMMAND test_partner_view)
add_executable(test_cat_profile test_cat_profile.cpp)
target_compile_definitions(test_cat_profile PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_cat_profile PRIVATE mgmp_expedition)
add_test(NAME test_cat_profile COMMAND test_cat_profile)
add_executable(test_journal test_journal.cpp)
target_compile_definitions(test_journal PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_journal PRIVATE mgmp_expedition)
add_test(NAME test_journal COMMAND test_journal)
add_test(NAME test_journal_native_first_use COMMAND test_journal --native-first-use)
add_test(NAME test_journal_native_bag_use COMMAND test_journal --native-bag-use)
add_test(NAME test_journal_bonus COMMAND test_journal --bonus)
if(MGMP_LIVE_INSPECT)
    target_include_directories(test_journal PRIVATE ${CMAKE_SOURCE_DIR}/lab)
    add_test(NAME test_journal_gear_diagnostics COMMAND test_journal --gear-diagnostics)
endif()
add_test(NAME test_journal_prior_review COMMAND test_journal --prior-review)

add_executable(test_expedition_progress test_expedition_progress.cpp)
target_compile_definitions(test_expedition_progress PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_expedition_progress PRIVATE mgmp_expedition)
add_test(NAME test_expedition_progress COMMAND test_expedition_progress)

add_executable(test_recovery test_recovery.cpp)
target_compile_definitions(test_recovery PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_recovery PRIVATE mgmp_expedition)
add_test(NAME test_recovery COMMAND test_recovery)

add_executable(test_recovery_install test_recovery_install.cpp)
target_compile_definitions(test_recovery_install PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX MGMP_RECOVERY_TEST)
target_compile_options(test_recovery_install PRIVATE /utf-8)
target_include_directories(test_recovery_install PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
target_link_libraries(test_recovery_install PRIVATE mgmp_expedition bcrypt advapi32 user32 shell32)
add_test(NAME test_recovery_install COMMAND test_recovery_install)

add_executable(test_expedition_loot test_expedition_loot.cpp)
target_compile_definitions(test_expedition_loot PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(test_expedition_loot PRIVATE mgmp_expedition)
add_test(NAME test_expedition_loot COMMAND test_expedition_loot)

add_executable(test_pair_link test_pair_link.cpp)
target_include_directories(test_pair_link PRIVATE ${CMAKE_SOURCE_DIR}/lab ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_pair_link COMMAND test_pair_link)
add_executable(test_expedition_wire test_expedition_wire.cpp)
target_include_directories(test_expedition_wire PRIVATE ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_expedition_wire COMMAND test_expedition_wire)

# Both drivers exercise the same production TCP + expedition code and the
# same isolated game/Steam boundary. Neither is linked into the game DLL.
add_library(mgmp_link_fixture OBJECT
    test_session_game.cpp
    test_session_steam.cpp
    ${CMAKE_SOURCE_DIR}/src/core/mgmp_config.cpp
    ${CMAKE_SOURCE_DIR}/src/core/mgmp_mem.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_session.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_leave.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_savefile.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_expedition.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_continuity.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_continue.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_checkpoint.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_follow.cpp
    ${CMAKE_SOURCE_DIR}/src/net/mgmp_net.cpp
    ${CMAKE_SOURCE_DIR}/src/net/mgmp_steam.cpp)
target_include_directories(mgmp_link_fixture PUBLIC ${CMAKE_SOURCE_DIR}/src/core
    ${CMAKE_SOURCE_DIR}/src/determinism ${CMAKE_SOURCE_DIR}/third_party ${CMAKE_SOURCE_DIR}/lab)
target_compile_definitions(mgmp_link_fixture PUBLIC
    WIN32_LEAN_AND_MEAN NOMINMAX MGMP_SESSION_TEST MGMP_STEAM_TEST _CRT_SECURE_NO_WARNINGS)
target_link_libraries(mgmp_link_fixture PUBLIC mgmp_expedition ws2_32 bcrypt)
add_executable(test_expedition_link test_expedition_link.cpp)
target_link_libraries(test_expedition_link PRIVATE mgmp_link_fixture)
add_executable(mgmp_ctl ${CMAKE_SOURCE_DIR}/tools/mgmp_ctl.cpp
    ${CMAKE_SOURCE_DIR}/tools/mgmp_lab_rpc.cpp
    ${CMAKE_SOURCE_DIR}/tools/mgmp_pair_client.cpp
    ${CMAKE_SOURCE_DIR}/tools/mgmp_ctl_pair.cpp
    ${CMAKE_SOURCE_DIR}/tools/mgmp_ctl_control.cpp
    ${CMAKE_SOURCE_DIR}/tools/mgmp_ctl_live.cpp mgmp_ctl_peer.cpp)
target_link_libraries(mgmp_ctl PRIVATE mgmp_link_fixture)
if(MGMP_LOCAL_HOME_PROBE AND MGMP_LIVE_CONTROL)
    target_compile_definitions(mgmp_ctl PRIVATE MGMP_LOCAL_HOME_PROBE)
endif()
target_compile_options(mgmp_ctl PRIVATE /utf-8 /W3)
set_target_properties(mgmp_ctl PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
# Offline stdin adapter. Never copied into the station or game directory.
add_executable(mgmp_save_probe ${CMAKE_SOURCE_DIR}/tools/mgmp_save_probe.cpp
    ${CMAKE_SOURCE_DIR}/src/session/mgmp_expedition_progress.cpp)
target_compile_definitions(mgmp_save_probe PRIVATE MGMP_OFFLINE_PROGRESS_VIEW)
target_include_directories(mgmp_save_probe PRIVATE ${CMAKE_SOURCE_DIR}/lab)
set_target_properties(mgmp_save_probe PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_executable(test_save_images test_save_images.cpp)
foreach(target IN ITEMS mgmp_save_probe test_save_images)
    target_link_libraries(${target} PRIVATE mgmp_expedition)
    target_compile_definitions(${target} PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_compile_options(${target} PRIVATE /utf-8 /W3)
    target_include_directories(${target} PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
endforeach()

add_executable(test_ctl_observer test_ctl_observer.cpp mgmp_ctl_peer.cpp observer_battle.cpp observer_level.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_control.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_control_box.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_control_prep.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_control_battle.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_inspect.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_inspect_battle.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_inspect_bar.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_inspect_level.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_inspect_map.cpp
    ${CMAKE_SOURCE_DIR}/lab/mgmp_inspect_prep.cpp
    ${CMAKE_SOURCE_DIR}/src/determinism/mgmp_ability.cpp
    ${CMAKE_SOURCE_DIR}/src/core/mgmp_rtti.cpp)
target_compile_definitions(test_ctl_observer PRIVATE MGMP_OBSERVER_FIXTURE)
target_link_libraries(test_ctl_observer PRIVATE mgmp_link_fixture advapi32)
if(MGMP_LOCAL_HOME_PROBE AND MGMP_LIVE_CONTROL)
    # Keep fixture-only identities out of both the real CLI and the DLL.
    get_target_property(peer_sources test_ctl_observer SOURCES)
    add_executable(test_local_peer ${peer_sources} observer_event.cpp
        ${CMAKE_SOURCE_DIR}/lab/mgmp_local_pause.cpp ${CMAKE_SOURCE_DIR}/lab/mgmp_local_event.cpp
        ${CMAKE_SOURCE_DIR}/lab/mgmp_local_resume.cpp)
    target_compile_definitions(test_local_peer PRIVATE MGMP_OBSERVER_FIXTURE MGMP_LOCAL_HOME_PROBE MGMP_LIVE_CONTROL)
    target_compile_options(test_local_peer PRIVATE /utf-8 /W3)
    target_link_libraries(test_local_peer PRIVATE mgmp_link_fixture advapi32 iphlpapi)
    get_target_property(ctl_sources mgmp_ctl SOURCES)
    add_executable(test_local_ctl ${ctl_sources})
    target_compile_definitions(test_local_ctl PRIVATE MGMP_RPC_FIXTURE MGMP_LOCAL_HOME_PROBE)
    target_compile_options(test_local_ctl PRIVATE /utf-8 /W3)
    target_link_libraries(test_local_ctl PRIVATE mgmp_link_fixture)
endif()
if(MGMP_LAB_PAIR)
    target_compile_definitions(test_steam PRIVATE MGMP_LAB_PAIR)
    target_include_directories(test_steam PRIVATE ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/lab)
    add_test(NAME test_pair_transport COMMAND test_steam --paired-start)
    set_tests_properties(test_pair_transport PROPERTIES LABELS steam_mock)
    target_compile_definitions(mgmp_link_fixture PRIVATE MGMP_LAB_PAIR)
    target_compile_definitions(test_ctl_observer PRIVATE MGMP_LAB_PAIR)
    target_sources(test_ctl_observer PRIVATE ${CMAKE_SOURCE_DIR}/lab/mgmp_pair.cpp)
    target_link_libraries(test_ctl_observer PRIVATE winmm)
endif()
set(tcp_outcomes box_bonus box_inventory_wait box_event_wait box_busy box_pause_map box_disconnect box_failed box_rng box_timeout box_moved box_unlock
                 box box_solo box_lost_ack box_abort box_mismatch box_change success fail halt drop drop_review drop_draft wrong_turn no_loot slot_changed stage_fail changed_mirror
                 guest_drop host_saved guest_saved slot_panel guest_quit host_quit slow_guest early_return
                 mismatch missing_redirect lost_return lost_snapshot lost_prepared lost_confirm
                 lost_receipt lost_review lost_pick lost_delivery lost_approval lost_applied bad_summary)
set(steam_outcomes box_bonus_steam box_inventory_wait_steam box_event_wait_steam box_busy_steam box_steam box_lab box_solo_lab box_solo_code steam_invite steam_code lab_copy lost_selection lost_selection_ack selection_timeout slow_selection
                   steam_lost_snapshot steam_lost_prepared steam_lost_review steam_lost_pick steam_lost_approval)
list(APPEND tcp_outcomes box_intro_host box_route box_route_cancel box_route_drop box_route_wrong box_route_mixed box_pause_map_drop)
list(APPEND tcp_outcomes box_idle_pause)
list(APPEND steam_outcomes box_intro_steam box_route_steam box_idle_pause_steam)
foreach(outcome IN LISTS tcp_outcomes steam_outcomes)
    add_test(NAME test_expedition_${outcome} COMMAND test_expedition_link ${outcome})
    set_tests_properties(test_expedition_${outcome} PROPERTIES TIMEOUT 25)
endforeach()

foreach(connection tcp invite code)
    add_test(NAME test_shared_${connection} COMMAND test_expedition_link shared_${connection})
    set_tests_properties(test_shared_${connection} PROPERTIES TIMEOUT 25)
endforeach()

# Isolate the real Winsock tests from the in-process Steam API double.
add_test(NAME test_resume_tcp COMMAND test_expedition_link cycle_tcp)
add_test(NAME test_resume_steam COMMAND test_expedition_link cycle_steam)
add_test(NAME test_resume_lab COMMAND test_expedition_link cycle_lab)
set_tests_properties(test_resume_tcp PROPERTIES TIMEOUT 95 LABELS tcp)
set_tests_properties(test_resume_steam test_resume_lab PROPERTIES TIMEOUT 95 LABELS steam_mock)
set_tests_properties(test_house_net test_admission test_shared_tcp PROPERTIES LABELS tcp)
foreach(outcome IN LISTS tcp_outcomes)
    set_tests_properties(test_expedition_${outcome} PROPERTIES LABELS tcp)
endforeach()
set_tests_properties(test_steam test_shared_invite test_shared_code PROPERTIES LABELS steam_mock)
foreach(outcome IN LISTS steam_outcomes)
    set_tests_properties(test_expedition_${outcome} PROPERTIES LABELS steam_mock)
endforeach()
add_executable(test_hashring test_hashring.cpp)
target_include_directories(test_hashring PRIVATE ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_hashring COMMAND test_hashring)

add_executable(test_timedelay test_timedelay.cpp)
target_include_directories(test_timedelay PRIVATE ${CMAKE_SOURCE_DIR}/src/determinism)
add_test(NAME test_timedelay COMMAND test_timedelay)

add_executable(test_barrier test_barrier.cpp)
target_include_directories(test_barrier PRIVATE ${CMAKE_SOURCE_DIR}/src/session)
add_test(NAME test_barrier COMMAND test_barrier)

add_executable(test_split test_split.cpp)
target_include_directories(test_split PRIVATE ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_split COMMAND test_split)

add_executable(test_spawn_control test_spawn_control.cpp)
target_include_directories(test_spawn_control PRIVATE ${CMAKE_SOURCE_DIR}/src/session)
add_test(NAME test_spawn_control COMMAND test_spawn_control)

add_executable(test_draft test_draft.cpp)
target_include_directories(test_draft PRIVATE ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/src/net)
add_test(NAME test_draft COMMAND test_draft)

add_executable(test_sigscan test_sigscan.cpp ${CMAKE_SOURCE_DIR}/src/core/mgmp_sigscan.cpp)
target_include_directories(test_sigscan PRIVATE ${CMAKE_SOURCE_DIR}/src/core)
add_test(NAME test_sigscan COMMAND test_sigscan)

add_executable(test_resolve_live test_resolve_live.cpp ${CMAKE_SOURCE_DIR}/src/core/mgmp_sigscan.cpp)
target_include_directories(test_resolve_live PRIVATE ${CMAKE_SOURCE_DIR}/src/core)
add_test(NAME test_resolve_live COMMAND test_resolve_live)
set_tests_properties(test_resolve_live PROPERTIES SKIP_RETURN_CODE 77)

if(MGMP_LOCAL_MENU_PROBE)
    add_executable(test_resolve_legacy test_resolve_legacy.cpp
        ${CMAKE_SOURCE_DIR}/src/core/mgmp_sigscan.cpp
        ${CMAKE_SOURCE_DIR}/src/core/mgmp_resolve.cpp)
    target_include_directories(test_resolve_legacy PRIVATE ${CMAKE_SOURCE_DIR}/src/core ${CMAKE_SOURCE_DIR}/lab)
    target_compile_definitions(test_resolve_legacy PRIVATE MGMP_LOCAL_MENU_PROBE)
    if(MGMP_LOCAL_HOME_PROBE AND MGMP_LIVE_CONTROL)
        target_compile_definitions(test_resolve_legacy PRIVATE MGMP_LOCAL_HOME_PROBE MGMP_LIVE_CONTROL)
    endif()
    add_test(NAME test_resolve_legacy COMMAND test_resolve_legacy)
    set_tests_properties(test_resolve_legacy PROPERTIES SKIP_RETURN_CODE 77)
endif()

add_executable(test_battleid test_battleid.cpp)
target_include_directories(test_battleid PRIVATE ${CMAKE_SOURCE_DIR}/src/session)
add_test(NAME test_battleid COMMAND test_battleid)

add_executable(test_aim_lifecycle test_aim_lifecycle.cpp
    ${CMAKE_SOURCE_DIR}/src/core/mgmp_mem.cpp
    ${CMAKE_SOURCE_DIR}/src/determinism/mgmp_ability.cpp)
target_include_directories(test_aim_lifecycle PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core ${CMAKE_SOURCE_DIR}/src/net
    ${CMAKE_SOURCE_DIR}/src/session ${CMAKE_SOURCE_DIR}/src/determinism
    ${CMAKE_SOURCE_DIR}/third_party)
target_compile_definitions(test_aim_lifecycle PRIVATE
    WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS NOMINMAX)
target_compile_options(test_aim_lifecycle PRIVATE /utf-8 /W3)
add_test(NAME test_aim_lifecycle COMMAND test_aim_lifecycle)

# The one test that compiles a piece of the mod rather than a header: the config
# reader is a .cpp because it owns the Config singleton, and it is worth covering
# because it is the only parser in the project whose input a human types.
add_executable(test_config test_config.cpp ${CMAKE_SOURCE_DIR}/src/core/mgmp_config.cpp)
target_include_directories(test_config PRIVATE
    ${CMAKE_SOURCE_DIR}/src/core ${CMAKE_SOURCE_DIR}/third_party)
target_compile_definitions(test_config PRIVATE
    WIN32_LEAN_AND_MEAN _CRT_SECURE_NO_WARNINGS NOMINMAX)
if(MGMP_LIVE_INSPECT)
    target_compile_definitions(test_config PRIVATE MGMP_LIVE_INSPECT)
endif()
add_test(NAME test_config COMMAND test_config)

find_program(MGMP_TEST_PYTHON NAMES python)
add_test(NAME test_mgmp_ctl_demo COMMAND mgmp_ctl --demo)
set_tests_properties(test_mgmp_ctl_demo PROPERTIES TIMEOUT 25 LABELS tcp)
if(MGMP_TEST_PYTHON)
    add_test(NAME test_quality COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_quality.py")
    add_test(NAME test_progression COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_progression.py")
    add_test(NAME test_save_lab COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_save_lab.py" "$<TARGET_FILE:mgmp_save_probe>" "$<TARGET_FILE:test_save_images>")
    if(TARGET mgmp_test)
        add_executable(test_station_update test_station_update.cpp)
        target_link_libraries(test_station_update PRIVATE mgmp_station_update)
        target_compile_definitions(test_station_update PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_compile_options(test_station_update PRIVATE /utf-8 /W3)
        target_include_directories(test_station_update PRIVATE ${CMAKE_SOURCE_DIR}/third_party)
        add_dependencies(test_station_update mgmp_test mgmp_station mgmp mgmp_loader mgmp_preflight)
        add_test(NAME test_station_update COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_station_channel.py"
            "$<TARGET_FILE:test_station_update>" "$<TARGET_FILE:mgmp_station>" "$<BOOL:${MGMP_LAB_PAIR}>")
    endif()
    add_test(NAME test_strict_trace COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_strict_trace.py")
    add_test(NAME test_automation_lab COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_automation_lab.py")
    add_test(NAME test_configured_pair COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_configured_pair.py" "$<TARGET_FILE:test_expedition_link>")
    set_tests_properties(test_configured_pair PROPERTIES TIMEOUT 40 LABELS tcp)
    add_test(NAME test_battle_sync COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_battle_sync.py")
    add_test(NAME test_paired_driver COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_paired_driver.py")
    add_test(NAME test_automation_duo COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_automation_duo.py" "$<TARGET_FILE:mgmp_ctl>" "$<TARGET_FILE:test_ctl_observer>")
    set_tests_properties(test_automation_duo PROPERTIES TIMEOUT 60 LABELS tcp)
    add_test(NAME test_live_check COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_live_check.py")
    add_executable(test_station_rpc test_station_rpc.cpp
        ${CMAKE_SOURCE_DIR}/tools/mgmp_pair_client.cpp
        ${CMAKE_SOURCE_DIR}/tools/mgmp_lab_rpc.cpp
        ${CMAKE_SOURCE_DIR}/tools/mgmp_ctl_control.cpp
        ${CMAKE_SOURCE_DIR}/tools/mgmp_ctl_live.cpp)
    target_include_directories(test_station_rpc PRIVATE ${CMAKE_SOURCE_DIR}/tools ${CMAKE_SOURCE_DIR}/lab)
    target_compile_options(test_station_rpc PRIVATE /utf-8 /W3)
    target_compile_definitions(test_station_rpc PRIVATE MGMP_RPC_FIXTURE WIN32_LEAN_AND_MEAN NOMINMAX)
    target_include_directories(test_station_rpc PRIVATE ${CMAKE_SOURCE_DIR}/src/core ${CMAKE_SOURCE_DIR}/third_party)
    target_link_libraries(test_station_rpc PRIVATE mgmp_expedition)
    add_test(NAME test_station_rpc COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_station_rpc.py" "$<TARGET_FILE:mgmp_ctl>"
        "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>")
    set_tests_properties(test_station_rpc PROPERTIES TIMEOUT 45 LABELS tcp)
    if(MGMP_LAB_PAIR)
        add_test(NAME test_pair_station COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Paired)
        set_tests_properties(test_pair_station PROPERTIES TIMEOUT 60)
        add_test(NAME test_pair_cycles COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Cycles)
        set_tests_properties(test_pair_cycles PROPERTIES TIMEOUT 45)
        add_test(NAME test_pair_prep COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Preparation)
        set_tests_properties(test_pair_prep PROPERTIES TIMEOUT 45)
        add_test(NAME test_pair_map COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Journey)
        set_tests_properties(test_pair_map PROPERTIES TIMEOUT 60)
        add_test(NAME test_pair_battle COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Combat)
        set_tests_properties(test_pair_battle PROPERTIES TIMEOUT 60)
        add_test(NAME test_pair_select COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" SelectSkill)
        set_tests_properties(test_pair_select PROPERTIES TIMEOUT 60)
        add_test(NAME test_pair_confirm COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" ConfirmTarget)
        set_tests_properties(test_pair_confirm PROPERTIES TIMEOUT 60)
        add_test(NAME test_pair_return COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Return)
        add_test(NAME test_pair_upgrade_return COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" UpgradeJourney)
        set_tests_properties(test_pair_return test_pair_upgrade_return PROPERTIES TIMEOUT 60)
        add_test(NAME test_pair_level COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" LevelChoice)
        add_test(NAME test_pair_level_control COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
            "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" LevelControl)
        set_tests_properties(test_pair_level test_pair_level_control PROPERTIES TIMEOUT 60)
        foreach(side IN ITEMS host guest)
            add_test(NAME test_pair_receipts_${side} COMMAND "${MGMP_TEST_PYTHON}" -B
                "${CMAKE_CURRENT_SOURCE_DIR}/test_pair_station.py" "$<TARGET_FILE:mgmp_ctl>"
                "$<TARGET_FILE:test_ctl_observer>" "$<TARGET_FILE:test_station_rpc>" Receipts.test_${side}_receipts)
            set_tests_properties(test_pair_receipts_${side} PROPERTIES TIMEOUT 60)
        endforeach()
    endif()
    add_test(NAME test_ctl_live COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_ctl_live.py" "$<TARGET_FILE:mgmp_ctl>" "$<TARGET_FILE:test_ctl_observer>")
    if(TARGET test_local_ctl)
        add_test(NAME test_local_encounter COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_local_encounter.py" "$<TARGET_FILE:test_local_ctl>"
            "$<TARGET_FILE:test_local_peer>")
        add_test(NAME test_local_reconnect COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_local_encounter.py" "$<TARGET_FILE:test_local_ctl>"
            "$<TARGET_FILE:test_local_peer>" LocalEncounter.rejoined_trace)
        add_test(NAME test_local_direct_event COMMAND "${MGMP_TEST_PYTHON}" -B
            "${CMAKE_CURRENT_SOURCE_DIR}/test_local_encounter.py" "$<TARGET_FILE:test_local_ctl>"
            "$<TARGET_FILE:test_local_peer>" LocalEncounter.direct_result_after_upgrades)
        set_tests_properties(test_local_encounter test_local_reconnect test_local_direct_event PROPERTIES TIMEOUT 60 LABELS tcp)
    endif()
    set_tests_properties(test_ctl_live PROPERTIES TIMEOUT 60 LABELS tcp)
    add_test(NAME test_ctl_skill COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_ctl_skill.py" "$<TARGET_FILE:mgmp_ctl>" "$<TARGET_FILE:test_ctl_observer>")
    set_tests_properties(test_ctl_skill PROPERTIES TIMEOUT 45 LABELS tcp)
    add_test(NAME test_ctl_prep COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_ctl_prep.py" "$<TARGET_FILE:mgmp_ctl>" "$<TARGET_FILE:test_ctl_observer>")
    set_tests_properties(test_ctl_prep PROPERTIES TIMEOUT 45 LABELS tcp)
    add_test(NAME test_mgmp_ctl COMMAND "${MGMP_TEST_PYTHON}" -B
        "${CMAKE_CURRENT_SOURCE_DIR}/test_mgmp_ctl.py" "$<TARGET_FILE:mgmp_ctl>")
    set_tests_properties(test_mgmp_ctl PROPERTIES TIMEOUT 65 LABELS tcp)
    add_test(NAME test_coop_trace
        COMMAND "${MGMP_TEST_PYTHON}" -B "${CMAKE_CURRENT_SOURCE_DIR}/test_coop_trace.py")
endif()

foreach(t test_proto test_hashring test_timedelay test_barrier test_split test_spawn_control test_draft test_battleid test_config)
    target_compile_options(${t} PRIVATE /W3)
endforeach()
