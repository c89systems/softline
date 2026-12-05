cmake_minimum_required(VERSION 3.24)
# Check attachment to declarations, separately from API/doc name parity.
set(declaration_patterns
  "^typedef (struct sl sl_t\\;|unsigned long sl_[a-z0-9_]+_t\\;|struct sl_[a-z0-9_]+[ \t]*\\{|enum sl_[a-z0-9_]+[ \t]*\\{)"
  "^(SL|SOFTLINE)_[A-Z0-9_]+([ \t]*=|[ \t]|$)"
  "^(int|size_t|unsigned int|unsigned char|char|const char[ \t]*\\*|sl_[a-z0-9_]+_t)[ \t]*[a-z][a-z0-9_]*\\;$"
  "^struct sl(_[a-z0-9_]+)?[ \t]*\\{"
  "^void[ \t]*\\*[ \t]*impl\\;"
  "\\(\\*[a-z][a-z0-9_]*\\)[ \t]*\\("
  "^(char[ \t]*\\*|const char[ \t]*\\*|void|int|size_t|sl_[a-z0-9_]*_t[ \t]*\\*|sl_t[ \t]*\\*|sl_readline_status_t)[ \t]*sl_[a-z0-9_]+\\("
  "^#include <c89cbor/io[.]h>$"
  "^#define (SOFTLINE_VERSION(_[A-Z]+)?|SL_[A-Z0-9_]+)([ \t]|$)")
foreach(relative include/softline/softline.h include/softline/www.h
    include/softline/terminal.h include/softline/transcript.h include/softline/form.h
    include/softline/cbor.h
    cmake/softline_version.h.in)
  file(STRINGS "${ROOT}/${relative}" lines ENCODING UTF-8)
  set(in_comment FALSE)
  set(documented FALSE)
  foreach(line IN LISTS lines)
    string(STRIP "${line}" line)
    if(line STREQUAL "")
      continue()
    endif()
    if(in_comment)
      if(line MATCHES "[^ \t*/]")
        set(documented TRUE)
      endif()
      if(line MATCHES "\\*/")
        set(in_comment FALSE)
      endif()
      continue()
    endif()
    if(line MATCHES "^(/\\*[*!]|//[/!])")
      message(FATAL_ERROR "${relative}: use ordinary block comments for API hover text")
    endif()
    if(line MATCHES "^/\\*")
      set(documented FALSE)
      if(line MATCHES "[^ \t*/]")
        set(documented TRUE)
      endif()
      if(NOT line MATCHES "\\*/")
        set(in_comment TRUE)
      endif()
      continue()
    endif()
    if(line STREQUAL "#define SOFTLINE_VERSION_H")
      set(documented FALSE)
      continue()
    endif()
    foreach(pattern IN LISTS declaration_patterns)
      if(line MATCHES "${pattern}" AND NOT documented)
        message(FATAL_ERROR "${relative}: missing API comment before ${line}")
      endif()
    endforeach()
    set(documented FALSE)
  endforeach()
  if(in_comment)
    message(FATAL_ERROR "${relative}: unterminated documentation comment")
  endif()
endforeach()
