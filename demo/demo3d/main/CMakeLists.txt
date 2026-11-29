# Дема: сцена (scene.c — без ESP, её же гоняет test/run.sh на ПК) и приложение ESP (demo3d.c).
idf_component_register(SRCS "demo3d.c" "scene.c"
                       PRIV_INCLUDE_DIRS "../../../ESP32 S3 Zero N8R8/Firmware/modules/sdk/include")
