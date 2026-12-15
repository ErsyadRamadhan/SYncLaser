# Third-Party Dependencies and Licensing Documentation

## 1. Clean-Room Implementation Statement
This codebase is an **original, clean-room implementation** developed by reverse engineering publicly observable behaviors, documentation, parameters, and specifications of LaserBridge (`https://laserbridge.net/` and `https://laserbridge.net/docs`), Resolume FFGL 2.1 plugin documentation, Resolume REST API OpenAPI schemas, and Pangolin BEYOND projection zone interfaces.

No proprietary source code, internal DLL exports, private certificates, or unauthorized assets from LaserBridge or Pangolin were copied or utilized.

---

## 2. Third-Party Dependencies

### 2.1. FreeFrame GL (FFGL 2.1 SDK) & ffglex
* **Source:** Official FreeFrame Open Source Specification (`vendor/ffgl/`).
* **License:** LGPL v2.1 / BSD-style open-source license.
* **Role:** Standard C++ interface for 64-bit OpenGL video effect plugins in Resolume Arena and Avenue.

### 2.2. GLEW (OpenGL Extension Wrangler Library)
* **Source:** GLEW 2.1.0 (`vendor/glew/`).
* **License:** Modified BSD License / MIT License.
* **Role:** Cross-driver OpenGL function pointer loading and initialization.

### 2.3. Platform SDKs
* **Windows Win32, WinSock2, WinHttp:**
  * Standard Microsoft Windows platform APIs provided with Windows operating systems.
  * Used for socket networking (`ws2_32.lib`), Webserver API synchronization (`winhttp.lib`), and Win32 message IPC (`user32.lib`).

### 2.4. Toolchain
* **Zig C++ Compiler (Clang 18.1.6):**
  * **License:** MIT License (Zig) / Apache 2.0 with LLVM Exception (Clang/LLVM).
  * **Role:** Self-contained, zero-dependency C++20 compiler targeting Windows x64.

---

## 3. Original Licensing Architecture

If licensing enforcement is desired for production distribution, the recommended architecture is:
1. **Machine Fingerprint Generation:** Cryptographic SHA-256 hash derived from motherboard UUID, CPU ID, and MAC address.
2. **Ed25519 Asymmetric Signature Verification:** The application embeds a 32-byte public key and validates an operator license key without contacting a remote server during live performances (ensuring zero-downtime offline operation in secure show environments).
3. **Fail-Open Policy:** Consistent with live entertainment safety standards, licensing checks NEVER trigger an abrupt cutoff during active video playback or laser emission.
