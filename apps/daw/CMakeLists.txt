# rgs-daw - the main program. Stays thin: it wires libraries together.
add_executable(rgs-daw
    main.cpp
    DawApp.cpp)

target_link_libraries(rgs-daw PRIVATE rgsdaw::core rgsdaw::ui rgsdaw::audio rgsdaw::model)
rgsdaw_set_warnings(rgs-daw)

# Fonts and other assets sit next to the executable, found via SDL_GetBasePath.
add_custom_command(TARGET rgs-daw POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${PROJECT_SOURCE_DIR}/assets" "$<TARGET_FILE_DIR:rgs-daw>/assets"
    COMMENT "Copying assets next to rgs-daw")
