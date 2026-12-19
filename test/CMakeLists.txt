set(QT_USE_QTTEST TRUE)

include_directories(../src/common)

set(ConfigurationTest_SRCS ConfigurationTest.cpp ../src/common/ConfigReader.cpp)
add_executable(ConfigurationTest ${ConfigurationTest_SRCS})
add_test(NAME Configuration COMMAND ConfigurationTest)

target_link_libraries(ConfigurationTest Qt${QT_MAJOR_VERSION}::Core Qt${QT_MAJOR_VERSION}::Test)

set(QMLThemeConfigTest_SRCS QMLThemeConfigTest.cpp ../src/common/ThemeConfig.cpp ../src/common/ThemeConfig.h)
add_executable(QMLThemeConfigTest ${QMLThemeConfigTest_SRCS})
target_include_directories(QMLThemeConfigTest PRIVATE ../src/common/)
add_test(NAME QMLThemeConfig COMMAND QMLThemeConfigTest -platform offscreen -input ${CMAKE_CURRENT_SOURCE_DIR}/QMLThemeConfigTest.qml WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(QMLThemeConfigTest PRIVATE Qt${QT_MAJOR_VERSION}::Quick Qt${QT_MAJOR_VERSION}::QuickTest)

set(SessionTest_SRCS SessionTest.cpp ../src/common/Configuration.cpp ../src/common/ConfigReader.cpp ../src/common/Session.cpp)
add_executable(SessionTest ${SessionTest_SRCS})
target_include_directories(SessionTest PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/../src/common)
add_test(NAME Session COMMAND SessionTest)
target_link_libraries(SessionTest Qt${QT_MAJOR_VERSION}::Core Qt${QT_MAJOR_VERSION}::Test)

file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mock-libexec")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mock-constants")
file(READ "${CMAKE_BINARY_DIR}/src/common/Constants.h" _SDDM_CONSTANTS_H)
string(REGEX REPLACE "#define LIBEXEC_INSTALL_DIR[ \t]+\"[^\"]*\""
       "#define LIBEXEC_INSTALL_DIR         \"${CMAKE_CURRENT_BINARY_DIR}/mock-libexec\""
       _SDDM_MOCK_CONSTANTS_H "${_SDDM_CONSTANTS_H}")
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/mock-constants/Constants.h" "${_SDDM_MOCK_CONSTANTS_H}")

add_executable(mock_sddm_helper
    mock_sddm_helper.cpp
    ../src/common/SafeDataStream.cpp
    ../src/auth/AuthPrompt.cpp
    ../src/auth/AuthRequest.cpp
)
set_target_properties(mock_sddm_helper PROPERTIES
    OUTPUT_NAME sddm-helper
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/mock-libexec"
)
target_include_directories(mock_sddm_helper PRIVATE ../src/common ../src/auth ${CMAKE_CURRENT_BINARY_DIR}/mock-constants)
target_link_libraries(mock_sddm_helper PRIVATE Qt${QT_MAJOR_VERSION}::Core Qt${QT_MAJOR_VERSION}::Network)

add_executable(BiometricAuthTest
    biometricauthtest.cpp
    ../src/auth/Auth.cpp
    ../src/auth/AuthPrompt.cpp
    ../src/auth/AuthRequest.cpp
    ../src/common/SafeDataStream.cpp
)
add_dependencies(BiometricAuthTest mock_sddm_helper)
target_include_directories(BiometricAuthTest BEFORE PRIVATE ${CMAKE_CURRENT_BINARY_DIR}/mock-constants)
target_include_directories(BiometricAuthTest PRIVATE ../src/auth ../src/common)
add_test(NAME BiometricAuth COMMAND BiometricAuthTest)
target_link_libraries(BiometricAuthTest PRIVATE Qt${QT_MAJOR_VERSION}::Core Qt${QT_MAJOR_VERSION}::Network Qt${QT_MAJOR_VERSION}::Qml Qt${QT_MAJOR_VERSION}::Test)
