add_executable(farplay_tests
	test_main.cpp
	test_core.cpp
	test_crash.cpp
	test_enhance.cpp
	test_extras.cpp
	test_features.cpp
	test_links.cpp
	test_recording.cpp
	test_reliability.cpp
	test_pacing.cpp
	test_report.cpp
	test_app.cpp
	test_discovery.cpp
	test_video.cpp)
target_compile_definitions(farplay_tests PRIVATE FARPLAY_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_link_libraries(farplay_tests PRIVATE farplay_core)
add_test(NAME farplay_tests COMMAND farplay_tests)
set_tests_properties(farplay_tests PROPERTIES TIMEOUT 400)
