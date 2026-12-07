#ifndef PMP_XR_HOST_ROOTPROPERTY_H
#define PMP_XR_HOST_ROOTPROPERTY_H

#include <stdint.h>

#include <string>
#include <vector>

namespace RootProperty
{
  struct Reading
  {
    bool reached = false;
    bool present = false;
    uint32_t value = 0;
    std::vector<uint32_t> values;
    std::string trouble;
  };

  struct Size
  {
    bool reached = false;
    uint32_t wide = 0;
    uint32_t tall = 0;
    std::string trouble;
  };

  Reading read(const char* name, const char* display = nullptr);
  Reading write(const char* name, uint32_t value);
  Reading writeAll(const char* name, const std::vector<uint32_t>& values,
                   const char* display = nullptr);
  Reading remove(const char* name, const char* display = nullptr);
  Size rootSize(const char* display = nullptr);
}

#endif
