#include <lamflow/plugin.hpp>

#include "image_kernel.hpp"
#include "matting_kernels.hpp"

namespace lamflow_image {
LAMFLOW_REGISTER_KERNEL_AS(LetterboxResizeKernel, "LetterboxResize");
LAMFLOW_REGISTER_KERNEL_AS(UnletterboxKernel, "Unletterbox");
LAMFLOW_REGISTER_KERNEL_AS(ImageToTensorKernel, "ImageToTensor");
LAMFLOW_REGISTER_KERNEL_AS(GuidedFilterKernel, "GuidedFilter");
LAMFLOW_REGISTER_KERNEL_AS(GaussianBlurKernel, "GaussianBlur");
LAMFLOW_REGISTER_KERNEL_AS(AlphaComposeKernel, "AlphaCompose");
}  // namespace lamflow_image

LAMFLOW_DEFINE_KERNEL_PLUGIN()
