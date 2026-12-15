# Підключаємо рецепти всіх пакетів цього дерева.
include $(sort $(wildcard $(BR2_EXTERNAL_LAB13_PATH)/package/*/*.mk))
