# rgs-daw - the main program. Stays thin: it wires libraries together.
add_executable(rgs-daw
    main.cpp)

target_link_libraries(rgs-daw PRIVATE rgsdaw::core)
rgsdaw_set_warnings(rgs-daw)
