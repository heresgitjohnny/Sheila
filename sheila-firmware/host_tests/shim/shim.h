// Just enough of ESP-IDF, on top of pthreads, to run main/app.c on a computer.
#pragma once
#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_ERR_NO_MEM 1
#define ESP_ERROR_CHECK(x) do { if ((x) != ESP_OK) { printf("ESP_ERROR_CHECK failed: %s\n", #x); abort(); } } while (0)
#define ESP_LOGI(tag, ...) ((void)tag)
#define ESP_LOGW(tag, ...) ((void)tag)
#define MALLOC_CAP_SPIRAM 0
#define MALLOC_CAP_INTERNAL 0
#define heap_caps_malloc(size, caps) malloc(size)
#define heap_caps_realloc(p, size, caps) realloc(p, size)
#define heap_caps_get_free_size(caps) 0u
#define esp_get_free_heap_size() 0u
int64_t esp_timer_get_time(void);
void esp_restart(void);

#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
typedef struct queue *QueueHandle_t;
typedef void *TaskHandle_t;
QueueHandle_t xQueueCreate(int length, size_t size);
int xQueueSend(QueueHandle_t q, const void *item, int timeout);
int xQueueReceive(QueueHandle_t q, void *item, int timeout);
int xTaskCreate(void (*f)(void *), const char *name, int stack, void *arg, int priority, TaskHandle_t *handle);
#define xTaskCreatePinnedToCore(f, name, stack, arg, priority, handle, core) xTaskCreate(f, name, stack, arg, priority, handle)
#define vTaskDelete(x) pthread_exit(NULL)
void vTaskDelay(int ms);
size_t strlcpy(char *to, const char *from, size_t size);
