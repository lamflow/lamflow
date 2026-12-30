#ifndef LAMFLOW_CPP_KERNELS_IMAGE_BUFFER_HPP_
#define LAMFLOW_CPP_KERNELS_IMAGE_BUFFER_HPP_

#include <cstdint>
#include <string>
#include <vector>

#include "lamflow/flow.h"
#include "../kernel_api.hpp"

namespace lamflow {
namespace detail {

struct ImageShape {
  int width = 0;
  int height = 0;
  int channels = 0;
};

bool ValidateImageBuffer(const LamFlowBuffer &buffer, ImageShape *shape,
                         std::string *error);
bool PackImageBuffer(const LamFlowBuffer &buffer, const ImageShape &shape,
                     std::vector<uint8_t> *pixels, std::string *error);
bool ReadImageBuffer(const LamFlowBuffer &buffer, ImageShape *shape,
                     std::vector<uint8_t> *pixels, std::string *error);
lamflow::Packet NewImagePacket(const ImageShape &shape, LamFlowBuffer *buffer);

} // namespace detail
} // namespace lamflow

#endif // LAMFLOW_CPP_KERNELS_IMAGE_BUFFER_HPP_
