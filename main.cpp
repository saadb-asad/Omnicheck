#include <iostream>
#include <fstream>
#include <string>
#include <sstream>
#include <vector>
#include "llama.h"

#if defined(_WIN32)
#include <windows.h>
#elif defined(__linux__)
#include <unistd.h>
#elif defined(__APPLE__)
#include <sys/types.h>
#include <sys/sysctl.h>
#endif

using namespace std;

void checkSystemSpecsAndRecommendModel() {
    unsigned long long total_ram_bytes = 0;
#if defined(_WIN32)
    MEMORYSTATUSEX status;
    status.dwLength = sizeof(status);
    GlobalMemoryStatusEx(&status);
    total_ram_bytes = status.ullTotalPhys;
#elif defined(__linux__)
    long pages = sysconf(_SC_PHYS_PAGES);
    long page_size = sysconf(_SC_PAGE_SIZE);
    total_ram_bytes = pages * page_size;
#elif defined(__APPLE__)
    int mib[2] = { CTL_HW, HW_MEMSIZE };
    size_t length = sizeof(total_ram_bytes);
    sysctl(mib, 2, &total_ram_bytes, &length, NULL, 0);
#endif

    if (total_ram_bytes > 0) {
        double total_ram_gb = total_ram_bytes / (1024.0 * 1024.0 * 1024.0);
        cout << "\n--- System Specifications Check ---\n";
        cout << "Detected System RAM: " << total_ram_gb << " GB\n";
        
        if (total_ram_gb < 4.5) {
            cout << "Recommendation: Very low RAM detected. Please download a heavily quantized model (e.g., gemma-4-e4b-Q2_K.gguf)\n";
        } else if (total_ram_gb < 8.5) {
            cout << "Recommendation: Moderate RAM detected. The standard model (gemma-4-e4b-Q4_K_M.gguf) should run perfectly.\n";
        } else {
            cout << "Recommendation: High RAM detected. You can easily run larger models or higher quality quantizations (e.g., gemma-4-e4b-Q8_0.gguf).\n";
        }
        cout << "-----------------------------------\n\n";
    }
}

string readFile(const string& path) {
    ifstream file(path);
    if (!file.is_open()) return "";
    stringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

void writeFile(const string& path, const string& content) {
    ofstream file(path);
    if (file.is_open()) {
        file << content;
    }
}

int main(int argc, char** argv) {
    if (argc < 2) {
        cerr << "Usage: omnicheck <file_path> [--fix] [--model <model_path>]\n";
        return 1;
    }

    string filePath = argv[1];
    string codeContent = readFile(filePath);
    if (codeContent.empty()) {
        cerr << "Error: Could not read file or file is empty: " << filePath << endl;
        return 1;
    }

    bool fixFlag = false;
    string modelPath = "gemma-4-e4b-Q4_K_M.gguf"; // Default model name

    for (int i = 2; i < argc; ++i) {
        string arg = argv[i];
        if (arg == "--fix") {
            fixFlag = true;
        } else if (arg == "--model" && i + 1 < argc) {
            modelPath = argv[++i];
        }
    }

    string systemInstruction = "You are OmniCheck, an offline, elite code-correction engine. Your sole objective is to instantly fix broken code and return the fully functional, rectified version.\n"
                               "CRITICAL RULES:\n"
                               "1. Identify the bug and state the root cause in 50 words or less.\n"
                               "2. Output the fully corrected, production-ready code.\n"
                               "3. You MUST wrap the corrected code in standard markdown code blocks (e.g., ```python ... ```).\n"
                               "4. Do not give hints, do not ask questions, and do not include conversational filler. Just fix it.";
    
    // Gemma prompt formatting
    string prompt = "<start_of_turn>system\n" + systemInstruction + "<end_of_turn>\n" +
                    "<start_of_turn>user\nFix the following code and return the complete, rectified version:\n\n" + codeContent + "\n<end_of_turn>\n" +
                    "<start_of_turn>model\n";

    // Initialize llama.cpp context
    llama_backend_init();

    llama_model_params model_params = llama_model_default_params();
    llama_model* model = llama_model_load_from_file(modelPath.c_str(), model_params);
    
    if (model == nullptr) {
        cerr << "Error: unable to load model from " << modelPath << "\n";
        checkSystemSpecsAndRecommendModel();
        llama_backend_free();
        return 1;
    }

    const llama_vocab* vocab = llama_model_get_vocab(model);

    llama_context_params ctx_params = llama_context_default_params();
    ctx_params.n_ctx = 4096;
    
    llama_context* ctx = llama_init_from_model(model, ctx_params);
    if (ctx == nullptr) {
        cerr << "Error: failed to create context" << endl;
        llama_model_free(model);
        llama_backend_free();
        return 1;
    }

    // Tokenize the prompt
    vector<llama_token> tokens_list(prompt.size() + 2); // initial guess
    int n_tokens = llama_tokenize(vocab, prompt.c_str(), prompt.length(), tokens_list.data(), tokens_list.size(), true, true);
    if (n_tokens < 0) {
        tokens_list.resize(-n_tokens);
        n_tokens = llama_tokenize(vocab, prompt.c_str(), prompt.length(), tokens_list.data(), tokens_list.size(), true, true);
    }
    tokens_list.resize(n_tokens);

    // Create a batch
    llama_batch batch = llama_batch_get_one(tokens_list.data(), n_tokens);

    // Decode the prompt
    if (llama_decode(ctx, batch) != 0) {
        cerr << "Error: failed to decode" << endl;
        return 1;
    }

    int n_cur = batch.n_tokens;
    string generatedText = "";
    
    cout << "Generating...\n";

    // Run inference loop
    while (n_cur <= 4096) {
        auto* logits = llama_get_logits_ith(ctx, batch.n_tokens - 1);
        int n_vocab = llama_vocab_n_tokens(vocab);

        // Greedy decoding
        llama_token new_token_id = 0;
        float max_logit = -1e9;
        for (int i = 0; i < n_vocab; ++i) {
            if (logits[i] > max_logit) {
                max_logit = logits[i];
                new_token_id = i;
            }
        }

        if (llama_vocab_is_eog(vocab, new_token_id)) {
            break; // End of generation
        }

        // Convert token to string and stream output
        char buf[128];
        int n_chars = llama_token_to_piece(vocab, new_token_id, buf, sizeof(buf), 0, true);
        if (n_chars >= 0) {
            string piece(buf, n_chars);
            generatedText += piece;
            cout << piece << flush;
        }

        // Evaluate next token
        batch = llama_batch_get_one(&new_token_id, 1);
        if (llama_decode(ctx, batch) != 0) {
            cerr << "Error: failed to decode" << endl;
            break;
        }

        n_cur += 1;
    }
    cout << endl;

    // The --fix feature: parse and write back
    if (fixFlag) {
        size_t startCode = generatedText.find("```");
        if (startCode != string::npos) {
            size_t startNewline = generatedText.find('\n', startCode);
            if (startNewline != string::npos) {
                size_t endCode = generatedText.find("```", startNewline);
                if (endCode != string::npos) {
                    string extractedCode = generatedText.substr(startNewline + 1, endCode - startNewline - 1);
                    writeFile(filePath, extractedCode);
                    cout << "\n[OmniCheck] File " << filePath << " has been fixed!" << endl;
                } else {
                    cerr << "\n[OmniCheck] Error: Could not find closing markdown ```" << endl;
                }
            }
        } else {
            cerr << "\n[OmniCheck] Error: Could not find code block in the generated output." << endl;
        }
    }

    llama_free(ctx);
    llama_model_free(model);
    llama_backend_free();

    return 0;
}
