#include <lamflow/opencv.hpp>

int main() {
  cv::Mat image(2, 2, CV_8UC1);
  lamflow::Packet packet = lamflow::AdoptMat(std::move(image));
  return packet.IsEmpty() ? 1 : 0;
}
