# SFTP destination tests (#1871): the address, folder and link rules and the bounded reply
# parser; and an opt-in run of the production provider and worker against a real OpenSSH
# server, the storage lab's (tests/integration/test_sftp_live.cpp).
if(BUILD_TESTING)
  add_executable(test_sftp_rules tests/unit/test_sftp_rules.cpp src/storage/sftp/SftpSsh.cpp)
  target_link_libraries(test_sftp_rules PRIVATE putgd_sftp_rules putgd_sftp_wire putgd_core Qt6::Test)
  add_test(NAME sftp_rules COMMAND test_sftp_rules)
  # #1890: storing one SFTP secret keeps the other when the keychain entry is locked.
  add_executable(test_sftp_store_secrets tests/unit/test_sftp_store_secrets.cpp)
  target_include_directories(test_sftp_store_secrets PRIVATE tests)
  target_link_libraries(test_sftp_store_secrets PRIVATE putgd_app putgd_sftp_rules putgd_core Qt6::Test)
  add_test(NAME sftp_store_secrets COMMAND test_sftp_store_secrets)
  # #3090: a removed destination takes its saved login with it, unless something else uses it.
  add_executable(test_forget_saved_login tests/unit/test_forget_saved_login.cpp)
  target_include_directories(test_forget_saved_login PRIVATE tests)
  target_link_libraries(test_forget_saved_login PRIVATE putgd_app putgd_proton putgd_core Qt6::Test)
  add_test(NAME forget_saved_login COMMAND test_forget_saved_login)
  add_executable(test_sftp_live EXCLUDE_FROM_ALL tests/integration/test_sftp_live.cpp)
  target_link_libraries(test_sftp_live PRIVATE putgd_sftp putgd_core Qt6::Test)
  add_dependencies(test_sftp_live putgd-sftp-worker putgd-sftp-askpass)
endif()
