/*
 * SPDX-FileCopyrightText: 2026 Inria
 * SPDX-License-Identifier: LGPL-2.1-only
 */

/**
 * @ingroup     examples
 * @{
 *
 * @file
 * @brief       Person detection with TensorFlow Lite Micro on images sent
 *              over stdio
 *
 * The application reads 96x96 grayscale images from stdin, runs the person
 * detection model of tflite-micro on them and prints the scores and the
 * inference duration as one JSON line per image.
 *
 * Protocol (host to device):
 * - `i`: print the information line about the model
 * - `c` followed by the 9216 bytes of the image (one byte per pixel, row
 *   by row): classify the image
 *
 * @author      Alexandre Abadie <alexandre.abadie@inria.fr>
 *
 * @}
 */

#include <cinttypes>
#include <cstdint>
#include <cstdio>

#include "kernel_defines.h"
#include "stdio_base.h"
#include "ztimer.h"

#include "tensorflow/lite/micro/micro_interpreter.h"
#include "tensorflow/lite/micro/micro_mutable_op_resolver.h"
#include "tensorflow/lite/micro/schema/schema_generated.h"

#include "blob/person_detect.tflite.h"

/* Input image of the model: 96x96 pixels, 1 channel (grayscale) */
static constexpr unsigned image_width = 96;
static constexpr unsigned image_height = 96;
static constexpr unsigned image_size = image_width * image_height;

/* Indexes of the categories in the output tensor of the model */
static constexpr unsigned no_person_index = 0;
static constexpr unsigned person_index = 1;

/* Memory used by the model for its input, output and intermediate tensors */
static constexpr unsigned tensor_arena_size = 136 * 1024;
alignas(16) static uint8_t tensor_arena[tensor_arena_size];

static tflite::MicroInterpreter *interpreter = nullptr;

static const char *kernels_name(void)
{
    return IS_USED(MODULE_TFLITE_MICRO_KERNELS_CMSIS_NN) ? "cmsis-nn" : "reference";
}

static bool setup_interpreter(void)
{
    const tflite::Model *model = tflite::GetModel(person_detect_tflite);
    if (model->version() != TFLITE_SCHEMA_VERSION) {
        printf("{\"error\":\"model schema version %u, expected %u\"}\n",
               (unsigned)model->version(), (unsigned)TFLITE_SCHEMA_VERSION);
        return false;
    }

    /* Only the operations used by the model are registered */
    static tflite::MicroMutableOpResolver<5> resolver;
    resolver.AddAveragePool2D(tflite::Register_AVERAGE_POOL_2D_INT8());
    resolver.AddConv2D(tflite::Register_CONV_2D_INT8());
    resolver.AddDepthwiseConv2D(tflite::Register_DEPTHWISE_CONV_2D_INT8());
    resolver.AddReshape();
    resolver.AddSoftmax(tflite::Register_SOFTMAX_INT8());

    static tflite::MicroInterpreter static_interpreter(model, resolver,
                                                       tensor_arena,
                                                       tensor_arena_size);
    if (static_interpreter.AllocateTensors() != kTfLiteOk) {
        puts("{\"error\":\"tensors allocation failed\"}");
        return false;
    }

    interpreter = &static_interpreter;
    return true;
}

static void print_info(void)
{
    printf("{\"model\":\"person_detect\",\"width\":%u,\"height\":%u,"
           "\"channels\":1,\"kernels\":\"%s\",\"arena_used\":%u}\n",
           image_width, image_height, kernels_name(),
           (unsigned)interpreter->arena_used_bytes());
}

static void read_exactly(uint8_t *buffer, size_t len)
{
    size_t received = 0;
    while (received < len) {
        ssize_t res = stdio_read(buffer + received, len - received);
        if (res > 0) {
            received += res;
        }
    }
}

/* Convert an int8 score of the output tensor to a percentage */
static unsigned score_percent(const TfLiteTensor *output, unsigned index)
{
    float probability = (output->data.int8[index] - output->params.zero_point)
                        * output->params.scale;
    return (unsigned)(probability * 100 + 0.5f);
}

static void classify(void)
{
    TfLiteTensor *input = interpreter->input(0);

    /* The pixels are received as unsigned bytes, the model expects them
     * shifted to the int8 range */
    read_exactly(input->data.uint8, image_size);
    for (unsigned i = 0; i < image_size; i++) {
        input->data.int8[i] = (int8_t)(input->data.uint8[i] - 128);
    }

    uint32_t start = ztimer_now(ZTIMER_USEC);
    TfLiteStatus status = interpreter->Invoke();
    uint32_t duration = ztimer_now(ZTIMER_USEC) - start;

    if (status != kTfLiteOk) {
        puts("{\"error\":\"inference failed\"}");
        return;
    }

    const TfLiteTensor *output = interpreter->output(0);
    unsigned person = score_percent(output, person_index);
    unsigned no_person = score_percent(output, no_person_index);
    printf("{\"label\":\"%s\",\"person\":%u,\"no_person\":%u,"
           "\"inference_us\":%" PRIu32 "}\n",
           (person > no_person) ? "person" : "no_person",
           person, no_person, duration);
}

int main(void)
{
    if (!setup_interpreter()) {
        return 1;
    }

    print_info();

    while (true) {
        uint8_t command;
        read_exactly(&command, 1);
        switch (command) {
        case 'i':
            print_info();
            break;
        case 'c':
            classify();
            break;
        default:
            /* ignore anything else, e.g. line endings */
            break;
        }
    }

    return 0;
}
