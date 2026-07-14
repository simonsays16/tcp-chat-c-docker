# Containerized TCP Chat in C

> Real-time, bidirectional chat application written in C — POSIX threads, AES-256-CBC encrypted authentication, persistent history, and full Docker isolation.

![C](https://img.shields.io/badge/C-00599C?style=for-the-badge&logo=c&logoColor=white)
![Docker](https://img.shields.io/badge/Docker-2496ED?style=for-the-badge&logo=docker&logoColor=white)
![OpenSSL](https://img.shields.io/badge/OpenSSL-721412?style=for-the-badge&logo=openssl&logoColor=white)
![Linux](https://img.shields.io/badge/Linux-FCC624?style=for-the-badge&logo=linux&logoColor=black)

![License](https://img.shields.io/badge/license-MIT-green)
![Grade](https://img.shields.io/badge/grade-19%2F20-brightgreen)

---

## Overview

A client/server chat system that lets two users exchange text messages in real time. Each component runs in its own isolated Docker container and communicates over a private virtual network via TCP sockets.

The project was built for the **Operating Systems & Virtualization** course (1st year, BSc in Digital Technologies and Information Security, ISCTE). It goes well beyond the base requirements, adding account authentication, reversible password encryption with OpenSSL, persistent per-conversation history, and a clean terminal UI.

**The technical challenge:** coordinate concurrent clients without races, keep the terminal responsive while simultaneously sending and receiving, and make three containers discover and talk to each other reliably in plain C, directly on top of the operating system's primitives (sockets, threads, mutexes, semaphores).

## Features

- **TCP client/server architecture** - one central server, one thread per client.
- **Concurrent send/receive** - each client runs a dedicated receive thread (POSIX `pthreads`), so the UI never blocks on `recv()` while waiting for keyboard input.
- **Account system** - login / registration with a synchronous, line-based authentication protocol.
- **Reversible password encryption** — AES-256-CBC via the OpenSSL `EVP` API; credentials are stored as hex, never as plaintext.
- **Persistent history** - the last 5 messages of a conversation are replayed when two users are paired. Stored per user pair, survives container teardown via a bind-mounted volume.
- **Safe concurrency** - a POSIX semaphore caps simultaneous clients; mutexes guard the shared client table and all file writes.
- **Graceful degradation** - automatic reconnection attempts, server-down detection, no-double-login enforcement, clean resource teardown on exit.
- **Polished terminal UX** - hidden password input (`termios`), in-place prompt redraw, and screen clearing when a peer leaves.

## Getting Started

### Prerequisites

- Docker and Docker Compose installed and running.

### Run with Docker

```bash
# 1. Build both images
docker compose build

# 2. Start the server in the background
docker compose up -d servidor

# 3. (optional) confirm it is healthy
docker compose ps        # should show "running (healthy)"

# 4. Open two clients, each in its own terminal
docker compose run --rm -it cliente   # terminal A
docker compose run --rm -it cliente   # terminal B

# 5. Tear everything down when finished
docker compose down
```

Data written to `./data/` (registered users and conversation history) stays on the host and persists across runs.

## Usage

On launch, each client shows an authentication menu:

```
[?] Login (0) ou Registar (1)?
```

- Enter **`1`** to register a new account, or **`0`** to log in.
- **Username:** at least 3 characters, letters and digits only (stored lowercase).
- **Password:** entered hidden (no echo); stored encrypted.

Once two users are authenticated, the server pairs them automatically and replays the last 5 messages of their shared history. Type a message and press **Enter** to send. Type **`exit`** to leave. When your peer leaves, press **Enter** to clear the screen and wait for a new partner.

## Project Structure

```
.
├── src/
│   ├── servidor.c          # server: auth, pairing, encryption, history
│   └── cliente.c           # client: threads, state machine, terminal UI
├── docs/
│   └── relatorio-tecnico.pdf
├── Dockerfile.servidor     # gcc + OpenSSL image
├── Dockerfile.cliente      # gcc image
├── docker-compose.yml      # orchestrates the 3 containers
├── README.md
├── LICENSE
└── .gitignore
```

## Security Notes & Limitations

This is an academic project; a few trade-offs are deliberate and documented:

- **Hardcoded key/IV.** The AES key and IV are embedded in the source. In production they should be injected via environment/secrets, and a fixed IV should never be reused across records.
- **Reversible encryption, not hashing.** The brief required reversible encryption with an external library, so passwords are decrypted and compared. A real system would store a salted one-way hash (e.g. Argon2 / bcrypt) instead.
- **Two concurrent users.** A semaphore intentionally caps the server at two simultaneous clients, matching the assignment scope.
- **UTF-8 backspace.** Deleting accented characters in the terminal can corrupt the multi-byte sequence. This is a known limitation of the byte-level input handling.

## Authors

Group 2 - Operating Systems & Virtualization, ISCTE Sintra.

- **Guilherme Rodrigues** ([@GR0driguez](https://github.com/GR0driguez))
- **Rodrigo Morgadinho** ([@RodrigoMorgadinho](https://github.com/RodrigoMorgadinho))
- **Simão Dias** ([@simonsays16](https://github.com/simonsays16))
- **Thaís Patrício** ([@thais14](https://github.com/thais14))

## License

Distributed under the MIT License. See `LICENSE` for details.
