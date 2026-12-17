add_unit_test(test_stats_pin test_stats_pin.c)
target_link_libraries(test_stats_pin PRIVATE moonlight-test-e2e)

add_unit_test(test_input_bypass test_input_bypass.c)
target_link_libraries(test_input_bypass PRIVATE moonlight-test-e2e)
