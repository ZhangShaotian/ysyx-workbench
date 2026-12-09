#include <am.h>
#include <klib.h>
#include <klib-macros.h>
#include <stdarg.h>

#if !defined(__ISA_NATIVE__) || defined(__NATIVE_USE_KLIB__)

/*
 * 最简版 printf：只支持 %d 和 %s，正好满足 am-kernels/tests/alu-tests 生成的测试程序
 *   printf("line %d: %s: %d  %s  %d  ==  %d =>  %s (%d)\n", ...);
 * 返回输出的字符数。
 */
int printf(const char *fmt, ...) {
  va_list ap;
  va_start(ap, fmt);      // 让 ap 指向 fmt 后面的第一个可变参数
  int cnt = 0;            // 已输出的字符数

  for (; *fmt != '\0'; fmt++) {
    if (*fmt != '%') {    // 普通字符：原样输出
      putch(*fmt);
      cnt++;
      continue;
    }

    fmt++;                // 跳过 '%'，看它后面的字母
    if (*fmt == 's') {    // %s：逐个输出字符串，直到 '\0'
      const char *s = va_arg(ap, const char *);
      while (*s != '\0') {
        putch(*s++);
        cnt++;
      }
    } else if (*fmt == 'd') {   // %d：有符号十进制
      int v = va_arg(ap, int);
      unsigned int u = v;
      if (v < 0) {        // 负数：先输出 '-'，再输出绝对值
        putch('-');
        cnt++;
        u = -u;           // 在无符号数上取负，0x80000000 也不会溢出
      }
      char buf[10];       // 32 位数最多 10 位十进制
      int len = 0;
      do {                // 从个位开始取，逆序存进 buf；do-while 保证 0 也输出一位
        buf[len++] = '0' + u % 10;
        u /= 10;
      } while (u != 0);
      while (len > 0) {   // 倒着输出，变回正常顺序
        putch(buf[--len]);
        cnt++;
      }
    } else {
      break;              // 其他格式（包括格式串以 '%' 结尾）不支持，停止输出
    }
  }

  va_end(ap);             // 与 va_start 成对出现
  return cnt;
}

int vsprintf(char *out, const char *fmt, va_list ap) {
  panic("Not implemented");
}

int sprintf(char *out, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);  
    // Initialize a 'va_list' to retrieve variable arguments.
    // The second parameter 'fmt' tells va_start where the fixed arguments end
    // so that the following arguments can be accessed one-by-one by va_arg.

    char *p = out;  
    // Output pointer, used to write generated characters into the buffer.

    while (*fmt) {  
        // Iterate through each character of the format string.
        if (*fmt == '%' && (*(fmt + 1) == 's' || *(fmt + 1) == 'd')) {
            fmt++;  // Skip '%' and move to the format specifier.

            if (*fmt == 's') {
                // Handle %s : fetch a 'char*' from variable arguments.
                char *str = va_arg(args, char *);
                // 'va_arg' retrieves the next argument from the va_list.
                // For %s the expected type is 'char *'.

                // Copy the entire string until its null terminator.
                while (*str)
                    *p++ = *str++;

            } else if (*fmt == 'd') {
                // Handle %d : fetch an integer.
                int num = va_arg(args, int);

                // Convert integer to decimal string (simple implementation).
                char buf[20];  
                // Temporary buffer for reversed digits.
                int i = 0;
                int neg = 0;

                if (num < 0) {
                    // If negative, remember the sign and convert to positive.
                    neg = 1;
                    num = -num;
                }

                // Convert digits to characters in reverse order.
                // Example: 123 -> '3','2','1'
                do {
                    buf[i++] = (num % 10) + '0';
                    num /= 10;
                } while (num > 0);

                if (neg)
                    buf[i++] = '-';  
                // Add negative sign at the end (still reversed).

                // Reverse the characters back when writing into output.
                while (i-- > 0)
                    *p++ = buf[i];
            }

        } else {
            // Normal character: copy directly to output buffer.
            *p++ = *fmt;
        }

        fmt++;  // Move to next character in the format string.
    }

    *p = '\0';  // Null-terminate the output buffer.

    va_end(args);
    // Clean up the va_list. (Not strictly needed on many platforms but required by C standard.)

    return p - out;  
    // Return the number of characters written (excluding the null terminator).
}

int snprintf(char *out, size_t n, const char *fmt, ...) {
  panic("Not implemented");
}

int vsnprintf(char *out, size_t n, const char *fmt, va_list ap) {
  panic("Not implemented");
}

#endif
