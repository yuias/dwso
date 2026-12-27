add_executable(dwso_ui_trial main.cpp ui_trial.manifest)
target_link_libraries(dwso_ui_trial PRIVATE dwso_shell dwso_mock_data dwso_fields_screen)
dwso_configure_target(dwso_ui_trial)

# The sheets are judged by looking at them. The tests only show that they can be written.
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/sheets")
foreach(dpi IN ITEMS 96 144 192)
    add_test(NAME ui_trial_sheet_${dpi}
        COMMAND dwso_ui_trial --png "${CMAKE_BINARY_DIR}/sheets/${dpi}.png" --dpi ${dpi})
    set_tests_properties(ui_trial_sheet_${dpi} PROPERTIES LABELS programs)
endforeach()
