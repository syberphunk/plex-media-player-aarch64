#include "RootProperty.h"

#ifdef PMP_XR_HOST_X11

#include <X11/Xatom.h>
#include <X11/Xlib.h>

#include <cstdio>

namespace
{
  enum Step
  {
    Look = 0,
    Put = 1,
    Take = 2
  };

  int g_refused = 0;

  int onRefused(Display*, XErrorEvent* event)
  {
    g_refused = event ? event->error_code : -1;
    return 0;
  }

  const long kMostItems = 16;

  RootProperty::Reading reach(const char* name, Step step, const std::vector<uint32_t>& values,
                              const char* where)
  {
    RootProperty::Reading reading;

    Display* display = XOpenDisplay(where);
    if (!display)
    {
      reading.trouble = "the X display would not open";
      return reading;
    }

    g_refused = 0;
    XErrorHandler before = XSetErrorHandler(onRefused);

    const Window root = DefaultRootWindow(display);
    const Atom atom = XInternAtom(display, name, False);

    if (step == Put)
    {
      std::vector<unsigned long> items(values.begin(), values.end());
      XChangeProperty(display, root, atom, XA_CARDINAL, 32, PropModeReplace,
                      reinterpret_cast<unsigned char*>(items.data()),
                      static_cast<int>(items.size()));
    }
    else if (step == Take)
      XDeleteProperty(display, root, atom);

    XSync(display, False);

    Atom actual = 0;
    int format = 0;
    unsigned long count = 0;
    unsigned long left = 0;
    unsigned char* data = nullptr;

    const int got = XGetWindowProperty(display, root, atom, 0L, kMostItems, False, XA_CARDINAL,
                                       &actual, &format, &count, &left, &data);
    if (got == 0 && data)
    {
      if (count >= 1 && format == 32)
      {
        const unsigned long* items = reinterpret_cast<unsigned long*>(data);
        reading.present = true;
        reading.value = static_cast<uint32_t>(items[0]);
        for (unsigned long item = 0; item < count; ++item)
          reading.values.push_back(static_cast<uint32_t>(items[item]));
      }
      XFree(data);
    }

    XSync(display, False);
    XSetErrorHandler(before);
    XCloseDisplay(display);

    if (g_refused != 0)
    {
      char text[64];
      std::snprintf(text, sizeof(text), "the X server refused with error %d", g_refused);
      reading.trouble = text;
      return reading;
    }

    reading.reached = true;
    return reading;
  }
}

namespace RootProperty
{
  Reading read(const char* name, const char* display)
  {
    return reach(name, Look, {}, display);
  }

  Reading write(const char* name, uint32_t value)
  {
    return reach(name, Put, {value}, nullptr);
  }

  Reading writeAll(const char* name, const std::vector<uint32_t>& values, const char* display)
  {
    return reach(name, Put, values, display);
  }

  Reading remove(const char* name, const char* display)
  {
    return reach(name, Take, {}, display);
  }

  Size rootSize(const char* where)
  {
    Size size;

    Display* display = XOpenDisplay(where);
    if (!display)
    {
      size.trouble = "the X display would not open";
      return size;
    }

    Window root = 0;
    int x = 0;
    int y = 0;
    unsigned int wide = 0;
    unsigned int tall = 0;
    unsigned int border = 0;
    unsigned int depth = 0;
    if (XGetGeometry(display, DefaultRootWindow(display), &root, &x, &y, &wide, &tall, &border,
                     &depth))
    {
      size.reached = true;
      size.wide = wide;
      size.tall = tall;
    }
    else
      size.trouble = "the root window has no geometry";

    XCloseDisplay(display);
    return size;
  }
}

#else

namespace RootProperty
{
  Reading read(const char*, const char*)
  {
    Reading reading;
    reading.trouble = "this build has no X11";
    return reading;
  }

  Reading write(const char*, uint32_t)
  {
    return read(nullptr, nullptr);
  }

  Reading writeAll(const char*, const std::vector<uint32_t>&, const char*)
  {
    return read(nullptr, nullptr);
  }

  Size rootSize(const char*)
  {
    Size size;
    size.trouble = "this build has no X11";
    return size;
  }

  Reading remove(const char*, const char*)
  {
    return read(nullptr, nullptr);
  }
}

#endif
