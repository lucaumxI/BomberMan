# Como rodar:

## Linux
- sudo apt install gcc libsdl2-dev
- gcc main.c video_pc.c -o bomberman -DHOST_TEST -lSDL2
- ./bomberman

## Windows
- pacman -S mingw-w64-x86_64-SDL2 mingw-w64-x86_64-gcc
- gcc main.c video_pc.c -o bomberman.exe -DHOST_TEST -lmingw32 -lSDL2main -lSDL2
- abre o .exe
