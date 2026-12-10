TensorFlow Lite Micro person detection
======================================

This example runs the person detection model of TensorFlow Lite Micro on
images sent by a Python script over the serial port. For each image, it
returns the probability that it contains a person and the duration of the
inference, measured on the device.

The model is a MobileNet trained on the Visual Wake Words dataset, it
classifies 96x96 grayscale images as "person" or "no_person". It is part of
the tflite-micro package, so it is not copied in this directory: the
application uses the version of the package. The model needs about 300 KiB
of flash and 85 KiB of RAM (136 KiB are reserved for its tensors).

On Cortex-M CPUs, the convolution kernels are optimized with CMSIS-NN, see
the documentation of the tflite-micro package. To compare with the reference
kernels, build the application with:

    DISABLE_MODULE=tflite-micro-kernels-cmsis_nn make BOARD=<board>

Usage
-----

Build and flash the application:

    make BOARD=<board> flash

Then send images with the `classify.py` script, which requires `pyserial` and
`Pillow`. The images can be in any format supported by Pillow, they are
converted to 96x96 grayscale (center crop, then resize):

    ./classify.py -p /dev/ttyACM0 photo.jpg images/

When an image is in a directory named `person` or `no_person`, the result is
checked against it and the accuracy is printed at the end:

```
model: person_detect (96x96), kernels: cmsis-nn, arena used: 82308 bytes

images/no_person/no_person.png no_person  person  28 %     250.9 ms  ok
images/person/person.png       person     person  94 %     250.9 ms  ok

2 images, inference: avg 250.9 ms, min 250.9 ms, max 250.9 ms
accuracy: 2/2 (100.0 %)
```

The port can also be a pyserial URL, e.g. `socket://<host>:20000` for a
serial port exposed over TCP (IoT-LAB nodes through an SSH tunnel).

On native, the script runs the application itself:

    make BOARD=native64
    ./classify.py --native bin/native64/tflite_person_detection.elf images/

Protocol
--------

The application reads commands from stdin and answers with one JSON object
per line:

- `i`: print the information about the model, e.g.
  `{"model":"person_detect","width":96,"height":96,"channels":1,"kernels":"cmsis-nn","arena_used":82308}`
- `c` followed by the 9216 bytes of the image (one byte per pixel, row by
  row): classify the image and print the result, e.g.
  `{"label":"person","person":94,"no_person":6,"inference_us":250964}`.
  The scores are percentages.

Inference duration
------------------

Measured with the two test images of the tflite-micro person detection
example (`tensorflow/lite/micro/examples/person_detection/testdata` in the
package). These BMP files store the pixels already shifted to the int8 range,
convert them to regular images before sending them:

```python
from PIL import Image
image = Image.open("person.bmp")
Image.frombytes("L", image.size, bytes(p ^ 0x80 for p in image.tobytes())).save("person.png")
```

The inference duration doesn't depend on the image:

| Board         | CPU                    | Reference kernels | CMSIS-NN kernels |
|---------------|------------------------|-------------------|------------------|
| nrf52840dk    | Cortex-M4F, 64 MHz     | 21661 ms          | 611 ms           |
| nrf5340dk-app | Cortex-M33, 128 MHz    | 8471 ms           | 251 ms           |
