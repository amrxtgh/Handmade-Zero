#include <SDL3/SDL.h>
#include <SDL3/SDL_audio.h>
#include <SDL3/SDL_events.h>
#include <SDL3/SDL_init.h>
#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_keycode.h>
#include <SDL3/SDL_log.h>
#include <SDL3/SDL_oldnames.h>
#include <SDL3/SDL_render.h>
#include <SDL3/SDL_scancode.h>
#include <SDL3/SDL_stdinc.h>
#include <SDL3/SDL_timer.h>
#include <SDL3/SDL_video.h>
#include <cerrno>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <ctime>
#include <sys/mman.h>
#include <math.h>
#include <time.h>

#if defined(__x86_64__)
#if defined(_MSC_VER)
#include <intrin.h>
#else
#include <x86intrin.h>
#endif
#endif

using real32 = float;
using int16 = int16_t;

const real32 Pi32 = 3.14159265359f;

#define internal        static
#define local_persist   static
#define global_variable static

global_variable bool GlobalRunning = true;

struct sdl_window_buffer {
    SDL_Texture *Texture;
    void *Memory;
    int Width;
    int Height;
    int BytesPerPixel;
    int Pitch;
};
struct sdl_window_dimensions {
    int Width;
    int Height;
};

struct game_input {
    int MoveX;
    int MoveY;
    bool ActionButton;
};


struct sdl_sound_output {
    int SamplePerSecond;
    real32 Phase;
    real32 ToneHz;       			// The pitch of the sound 
    int16_t ToneVolume;
    uint32_t RunningSampleIndex;
    int BytesPerSample;
    int WavePeriod;

    // The actual SDL3 "pipe" we push audio
    SDL_AudioStream* Stream;
    int TargetBufferBytes; // How many bytes ahead of the play cursor we want to stay
    int MaxSamplesPerFrame; // The absolute maximum samples we could write in a single game frame
    int16* SampleBuffer; 	// The actual block of memory to write the math data
};

    internal sdl_window_dimensions
GetRendererOutputDimensions(SDL_Renderer *Renderer) 
{
    sdl_window_dimensions Result = {};
    if (!SDL_GetCurrentRenderOutputSize(Renderer, &Result.Width, &Result.Height)) {
        SDL_Log("Couldn't get renderer output size: %s", SDL_GetError());
        Result.Width=0;
        Result.Height=0;
    }	
    return Result;
}

// Kind of RAM image 
global_variable sdl_window_buffer GlobalBackBuffer;


// This function rebuilds everything old memory is replaced by the new 
internal bool
ResizeBackbuffer(SDL_Renderer *Renderer, sdl_window_buffer *Buffer, int Width, int Height) {
    if (Buffer->Memory != nullptr && Buffer->Memory != MAP_FAILED) {
        if (munmap(Buffer->Memory, Buffer->Width * Buffer->Height * Buffer->BytesPerPixel) != 0) {
            SDL_Log("munmap failed, errno=%d", errno);
            return false;
        };
    }

    Buffer->Memory = nullptr;
    if (Buffer->Texture) {
        SDL_DestroyTexture(Buffer->Texture);
        Buffer->Texture = nullptr;
    }

    // Set Dimensions 
    Buffer->Width = Width;
    Buffer->Height = Height;
    Buffer->BytesPerPixel = 4;
    Buffer->Pitch = Buffer->Width * Buffer->BytesPerPixel;

    // Allocating the raw memory
    size_t BufferSize = size_t(Buffer->Width) * size_t(Buffer->Height) * size_t(Buffer->BytesPerPixel);
    void *NewMemory = mmap(0,
            BufferSize,
            PROT_READ | PROT_WRITE,
            MAP_PRIVATE | MAP_ANONYMOUS,
            -1,
            0);
    if (NewMemory == MAP_FAILED) {
        SDL_Log("mmap failed, errno=%d", errno);
        return false;
    }
    Buffer->Memory = NewMemory;

    Buffer->Texture = SDL_CreateTexture(
            Renderer,
            SDL_PIXELFORMAT_ARGB8888,
            SDL_TEXTUREACCESS_STREAMING,
            Buffer->Width,
            Buffer->Height
            );
    if (!Buffer->Texture) {
        SDL_Log("SDL_CreateTexture failed: %s", SDL_GetError());
        munmap(Buffer->Memory, BufferSize);
        Buffer->Memory = nullptr;
        return false;
    }
    return true;
}

// generate the chunk of sin wave samples
    internal void 
InitAudioBuffer(sdl_sound_output *SoundOutput, SDL_AudioStream *AudioStream) 
{
    SoundOutput->Stream = AudioStream;


    // Allocate the workspace buffer big enough to hold 1/30th of a second of audio max per frame
    // Only allocate if not already allocated (first call only)
    if (SoundOutput->SampleBuffer == NULL) {
        SoundOutput->MaxSamplesPerFrame = SoundOutput->SamplePerSecond / 30;
        SoundOutput->SampleBuffer = (int16_t*)SDL_malloc(SoundOutput->MaxSamplesPerFrame * SoundOutput->BytesPerSample);
        if (SoundOutput->SampleBuffer == NULL) {
            SDL_Log("SDL_malloc for sample buffer failed: %s", SDL_GetError());
            return;
        }
    }

    // Look at the `SoundOutput` structure and execute three phase:
    int QueuedBytes = SDL_GetAudioStreamQueued(SoundOutput->Stream);
    int BytesToWrite = SoundOutput->TargetBufferBytes - QueuedBytes;
    if (BytesToWrite > 0) {
        int SamplesToWrite = BytesToWrite / SoundOutput->BytesPerSample;

        if (SamplesToWrite > SoundOutput->MaxSamplesPerFrame) {
            SamplesToWrite = SoundOutput->MaxSamplesPerFrame;
        }
        // generate (write numbers into our SampleBuffer array)
        int16_t* DestSample = SoundOutput->SampleBuffer;

        real32 TwoPi = 2.0f * Pi32;
        real32 Phase = SoundOutput->Phase;
        real32 PhaseStep = TwoPi*SoundOutput->ToneHz/SoundOutput->SamplePerSecond;

        for (int SampleIndex = 0; SampleIndex < SamplesToWrite; ++SampleIndex) {
            int16_t SampleValue = (int16_t)(std::sin(Phase) * SoundOutput->ToneVolume);

            *DestSample++ = SampleValue;
            *DestSample++ = SampleValue;

            // fmod removes complete TwoPi cycles and keeps the remainder
            Phase = std::fmod(Phase+PhaseStep, TwoPi);
        }
        SoundOutput->Phase = Phase;
        // add the chunk to the SDL queue
        SDL_PutAudioStreamData(SoundOutput->Stream, SoundOutput->SampleBuffer, SamplesToWrite*SoundOutput->BytesPerSample);
    }
}

// it calculates the each pixels and writes it to the RAM
internal void
RenderWeirdGradient(sdl_window_buffer *Buffer, int BlueOffset, int GreenOffset) {
    uint8_t *Row = (uint8_t *)Buffer->Memory;
    for (int Y = 0; Y < Buffer->Height; ++Y) {
        uint32_t *Pixel = (uint32_t *)Row;
        for (int X = 0; X < Buffer->Width; ++X) {
            uint8_t Blue = (X + BlueOffset);
            uint8_t Green = (Y + GreenOffset);
            uint8_t Red = 0;
            uint8_t Alpha = 255;
            *Pixel++ = (uint32_t(Alpha) << 24) |

                (uint32_t(Red) << 16) |
                (uint32_t(Green) << 8) |
                uint32_t(Blue);
        }
        Row += Buffer->Pitch;
    }
}

struct key_state {
    bool IsDown; 		    //held right now, persists across frame
    int TransitionCount;	// down/up changes during this frame only
};

global_variable key_state Keys[SDL_SCANCODE_COUNT];

// translate the SDL key event into an update to saved keyboard state
    internal void 
HandleKeyboardEvent(bool *GlobalRunning,
        const SDL_KeyboardEvent *KeyEvent) 
{
    if (KeyEvent->repeat) {
        return;
    }

    key_state *State = &Keys[KeyEvent->scancode];
    if (State->IsDown != KeyEvent->down) {
        State->IsDown = KeyEvent->down;
        ++State->TransitionCount;
    }
    if (KeyEvent->key == SDLK_ESCAPE && KeyEvent->down) {
        *GlobalRunning = false;
    }
}
int main(int argc, char *argv[]) {
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        SDL_Log("SDL could not initialize! SDL error: %s\n", SDL_GetError());
        return 1;
    }


    SDL_PropertiesID Props = SDL_CreateProperties();
    SDL_SetStringProperty(Props, SDL_PROP_WINDOW_CREATE_TITLE_STRING, "Handmade Zero");
    SDL_SetNumberProperty(Props, SDL_PROP_WINDOW_CREATE_WIDTH_NUMBER, 1280);
    SDL_SetNumberProperty(Props, SDL_PROP_WINDOW_CREATE_HEIGHT_NUMBER, 720);
    SDL_SetBooleanProperty(Props, SDL_PROP_WINDOW_CREATE_RESIZABLE_BOOLEAN, true);
    SDL_Window* Window = SDL_CreateWindowWithProperties(Props);
    SDL_DestroyProperties(Props);

    if (!Window) {
        SDL_Log("Window could not be created! SDL_Error: %s\n", SDL_GetError());
        SDL_Quit();
        return 1;
    }
    SDL_Renderer* Renderer = SDL_CreateRenderer(Window, NULL);

    if (!Renderer) {
        SDL_Log("Renderer creation failed: %s\n", SDL_GetError());
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 1;
    }


    if (!ResizeBackbuffer(Renderer, &GlobalBackBuffer, 1280, 720)) {
        SDL_DestroyRenderer(Renderer);
        SDL_DestroyWindow(Window);
        SDL_Quit();
        return 1;
    }

    // Describing SDL3 the kind of format we want to generate 
    SDL_AudioSpec AudioSpec = {};
    AudioSpec.format = SDL_AUDIO_S16LE;   // Signed 16-bit Little Endian PCM
    AudioSpec.channels = 2;
    AudioSpec.freq = 48000;

    // opeing the default playback device
    SDL_AudioStream *AudioStream = SDL_OpenAudioDeviceStream(
            SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
            &AudioSpec,
            NULL,
            NULL);
    if (!AudioStream) {
        SDL_Log("Failed to open audio device stream: %s\n", SDL_GetError());
    }


    // prepare the audio state, fills the audio queue and starts playback
    sdl_sound_output SoundOutput = {};
    SoundOutput.SamplePerSecond = 48000;
    SoundOutput.ToneHz = 256.0f;
    SoundOutput.ToneVolume = 3000;
    SoundOutput.BytesPerSample = sizeof(int16_t) * 2;
    SoundOutput.TargetBufferBytes = (SoundOutput.SamplePerSecond/15)*SoundOutput.BytesPerSample;
    if (AudioStream) {
        // here two calls fills the 12800-byte target
        InitAudioBuffer(&SoundOutput, AudioStream);
        InitAudioBuffer(&SoundOutput, AudioStream);
        SDL_ResumeAudioStreamDevice(AudioStream);
    }


    int XOffset = 0;
    int YOffset = 0;

    uint64_t PerfCountFrequency = SDL_GetPerformanceFrequency();	// returns the number of clock ticks per second 
    uint64_t LastCounter = SDL_GetPerformanceCounter();				// returns high-resoultions timer ticks

    // Game Loop
    while (GlobalRunning) {
        // sets every TransitionCount to zero. It doesn't clear IsDown
        // Each hold key must stay each frame
        for (int i = 0; i < SDL_SCANCODE_COUNT; ++i) {
            Keys[i].TransitionCount = 0;
        }
        SDL_Event Event;
        while (SDL_PollEvent(&Event)) {
            if (Event.type == SDL_EVENT_QUIT ||
                    Event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED) {
                GlobalRunning = false;
            }
            else if (Event.type == SDL_EVENT_WINDOW_RESIZED ||
                    Event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {

                sdl_window_dimensions NewDimensions =
                    GetRendererOutputDimensions(Renderer);

                if (NewDimensions.Width>0 &&
                        NewDimensions.Height>0 &&
                        (NewDimensions.Width != GlobalBackBuffer.Width ||
                         NewDimensions.Height != GlobalBackBuffer.Height)) {
                    SDL_Log("Resizing Backbuffer to %d x %d", NewDimensions.Width, NewDimensions.Height);

                    if (!ResizeBackbuffer(Renderer, &GlobalBackBuffer,
                                NewDimensions.Width, NewDimensions.Height)) {
                        GlobalRunning = false;
                    }
                }
            }
            else if (Event.type == SDL_EVENT_KEY_DOWN || Event.type == SDL_EVENT_KEY_UP) {
                HandleKeyboardEvent(&GlobalRunning, &Event.key);
            }
            else if (Event.type == SDL_EVENT_WINDOW_FOCUS_LOST) 
            {
                for (int i = 0; i < SDL_SCANCODE_COUNT; ++i) {
                    Keys[i].IsDown = false;
                    Keys[i].TransitionCount = 0;
                }
            }
            if (!GlobalRunning) {
                break; // stop processing events
            }
        }

        if (!GlobalRunning) {
            break; // leave the game loop before rendering
        }
        // after processing events
        uint64_t CurrentCounter = SDL_GetPerformanceCounter();
        uint64_t ElapsedTicks = CurrentCounter - LastCounter;
        real32 DeltaTime = (real32)ElapsedTicks/(real32)PerfCountFrequency;
        LastCounter = CurrentCounter;

        game_input Input {};
        real32 ToneDirection = 0.0f;

        if (Keys[SDL_SCANCODE_W].IsDown ||
                Keys[SDL_SCANCODE_UP].IsDown) {
            Input.MoveY -= 4;
            ToneDirection += 1.0f;
        }

        if (Keys[SDL_SCANCODE_S].IsDown ||
                Keys[SDL_SCANCODE_DOWN].IsDown) {
            Input.MoveY += 4;
            ToneDirection -= 1.0f;
        }

        if (Keys[SDL_SCANCODE_A].IsDown ||
                Keys[SDL_SCANCODE_LEFT].IsDown) {
            Input.MoveX -= 4;
        }

        if (Keys[SDL_SCANCODE_D].IsDown ||
                Keys[SDL_SCANCODE_RIGHT].IsDown) {
            Input.MoveX += 4;
        }

        Input.ActionButton = Keys[SDL_SCANCODE_SPACE].IsDown;

        SoundOutput.ToneHz += ToneDirection * 120.0f * DeltaTime;
        if (SoundOutput.ToneHz < 50.0f) SoundOutput.ToneHz = 50.0f;
        if (SoundOutput.ToneHz > 4000.0f) SoundOutput.ToneHz = 4000.0f;

        if (AudioStream) {
            int QueueBytes = SDL_GetAudioStreamQueued(AudioStream); 
            if (QueueBytes < SoundOutput.TargetBufferBytes) {
                InitAudioBuffer(&SoundOutput, AudioStream);
            };
        }

        XOffset += Input.MoveX;
        YOffset += Input.MoveY;

        RenderWeirdGradient(&GlobalBackBuffer, XOffset, YOffset);

        // it uploads the RAM image to GPU memory
        SDL_UpdateTexture(GlobalBackBuffer.Texture, NULL, GlobalBackBuffer.Memory, GlobalBackBuffer.Pitch);

        SDL_RenderTexture(Renderer, GlobalBackBuffer.Texture, NULL, NULL);
        SDL_RenderPresent(Renderer);
    }
    if (GlobalBackBuffer.Memory) {
        munmap(GlobalBackBuffer.Memory,
                GlobalBackBuffer.Width * GlobalBackBuffer.Height * GlobalBackBuffer.BytesPerPixel);
    }
    if (GlobalBackBuffer.Texture) SDL_DestroyTexture(GlobalBackBuffer.Texture);
    if (SoundOutput.SampleBuffer) {
        SDL_free(SoundOutput.SampleBuffer);
        SoundOutput.SampleBuffer = nullptr;
    }
    if (AudioStream) {
        SDL_DestroyAudioStream(AudioStream);
    }
    SDL_DestroyRenderer(Renderer);
    SDL_Quit();
    return 0;
}
