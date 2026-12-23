// SPDX-License-Identifier: GPL-3.0-only
// Runs FUTO Swipe and CleverKeys for the touch keyboard. Answers one request per swipe over a named pipe. Nothing
// leaves this PC, and swipes are only written to disk with --log. Started by the background part of the app with
// --data=<folder with the models>, --engines=<those to load> and --pipe=<name>.
//
// Request (UTF-8 lines): "engines=futo,cleverkeys,swiftkey" with any subset of them, "x,y,t x,y,t ...", previous
// words (tab-separated, oldest first), then SwiftKey's candidates as "word<TAB>penalty".
// Reply: words, best first, one per line.
#include <executorch/extension/data_loader/buffer_data_loader.h>
#include <executorch/extension/memory_allocator/malloc_memory_allocator.h>
#include <executorch/extension/threadpool/threadpool.h>
#include <executorch/runtime/executor/program.h>
#include <executorch/runtime/platform/runtime.h>
#include <swipe_decoder/beam_search.hpp>
#include <swipe_decoder/trie.hpp>
#include <windows.h>
#include "layout.h"
#include <onnxruntime_c_api.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <map>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>
#include <vector>

namespace et = ::executorch::runtime;
using ::executorch::aten::ScalarType;
using Floats = std::vector<float>;

bool register_operations();

constexpr int STEPS = 64, KEYS = 64, LETTERS = 26, CLASSES = 27;  // CLASSES: the letters and "nothing"
constexpr float KEY_X[] = {.1f, .6f, .4f, .3f, .25f, .4f, .5f, .6f, .75f, .7f, .8f, .9f, .8f, .7f, .85f, .95f, .05f, .35f, .2f, .45f, .65f, .5f, .15f, .3f, .55f, .2f};
// On the Windows keyboard the bottom row sits half a key further left than on the phone keyboards FUTO's models learned
// from: M is right below I. Without this, a swipe from I to M ends between N and M.
constexpr float BOTTOM_ROW_SHIFT = .05f;
// Even then the models only see an M from the middle of the key on. Moving the swipe a little more, and counting how far
// (in keys, squared) it ended from a word's last letter, puts the border between the keys. Tuned on public swipes.
constexpr float EXTRA_SHIFT = .02f;
// The start counts more, as fingers land more exactly than they lift. In a straight swipe it counts far more: "out" and
// "it" are one line, so only the start tells them apart, while the models go by which word is more common.
constexpr double START_WEIGHT = 6, START_WEIGHT_STRAIGHT = 45, END_WEIGHT = 1.5, END_LIMIT = 2.25;
constexpr double BENT = .93, STRAIGHT = .97;  // the distance from start to end, divided by the length of the swipe
// Size of the letter area in the units Windows passes to its engine, measured from recorded swipes.
constexpr double WIDTH = 300, HEIGHT = 135;
// FUTO's tuned weights: gamma, lambda, beta, gamma_prune, beta_prune, and alpha for the context model. The second
// pair is for a swipe encoder without its English decoder, used for CleverKeys.
struct Weights { float with_context[5], no_context[5]; double alpha; };
constexpr Weights FUTO = {{.1017f, .0059f, 2.3241f, .1902f, 1.2727f}, {.5949f, .0134f, .7271f, .1902f, 1.2727f}, .7016};
constexpr Weights ENCODER_ONLY = {{.0422f, .0244f, 3.0490f, .2566f, 1.0054f}, {.4056f, .0176f, .9866f, .4234f, 1.0382f}, .6638};

static void check(bool ok, const char* what) {
    if (!ok) throw std::runtime_error(what);  // never contains typed words
}

static std::string read_file(const char* path) {
    std::unique_ptr<FILE, int (*)(FILE*)> file(fopen(path, "rb"), fclose);
    check(!!file, "a file is missing");
    fseek(file.get(), 0, SEEK_END);
    std::string data(ftell(file.get()), '\0');
    rewind(file.get());
    check(fread(data.data(), 1, data.size(), file.get()) == data.size(), "a file can't be read");
    return data;
}

static std::vector<std::string> split(std::string_view text, char at) {
    std::vector<std::string> parts;
    for (size_t start = 0;;) {
        const size_t end = text.find(at, start);
        parts.emplace_back(text.substr(start, end - start));
        if (end == std::string_view::npos) return parts;
        start = end + 1;
    }
}

static std::string lower(const std::string& word) {
    if (std::all_of(word.begin(), word.end(), [](char c) { return (unsigned char)c < 128; })) {
        std::string low = word;
        for (char& c : low) if (c >= 'A' && c <= 'Z') c += 32;
        return low;
    }
    wchar_t wide[256], low[256];
    char out[768];
    const int size = MultiByteToWideChar(CP_UTF8, 0, word.data(), (int)word.size(), wide, 256);
    const int lowered = size ? LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, wide, size, low, 256, nullptr, nullptr, 0) : 0;
    const int bytes = lowered ? WideCharToMultiByte(CP_UTF8, 0, low, lowered, out, sizeof(out), nullptr, nullptr) : 0;
    return bytes ? std::string(out, bytes) : word;
}

static std::string letters(const std::string& low) {
    std::string only;
    for (char c : low) if (c >= 'a' && c <= 'z') only += c;
    return only;
}

// Words with their scores, in the order they were added.
struct Scores {
    std::vector<std::pair<std::string, double>> list;
    std::unordered_map<std::string, size_t> at;
    void best(const std::string& word, double score) {
        const auto [found, is_new] = at.try_emplace(word, list.size());
        if (is_new) list.emplace_back(word, score);
        else list[found->second].second = std::max(list[found->second].second, score);
    }
};

// --- models --------------------------------------------------------------------

struct Input { ScalarType type; std::vector<int32_t> shape; void* data; };
struct Output { std::vector<int64_t> shape; Floats values; };

// One of FUTO's models, in ExecuTorch's format.
class Model {
    struct Method {
        std::vector<std::unique_ptr<uint8_t[]>> planned;
        std::vector<et::Span<uint8_t>> spans;
        std::unique_ptr<et::HierarchicalAllocator> memory;
        ::executorch::extension::MallocMemoryAllocator allocator, temporary;
        std::unique_ptr<et::MemoryManager> manager;
        std::optional<et::Method> method;
    };
    std::unique_ptr<uint8_t, void (*)(void*)> data_{nullptr, _aligned_free};
    std::unique_ptr<::executorch::extension::BufferDataLoader> loader_;
    std::optional<et::Program> program_;
    std::map<std::string, Method> methods_;

public:
    explicit Model(const char* path) {
        const std::string file = read_file(path);
        data_.reset((uint8_t*)_aligned_malloc(file.size(), 4096));
        check(!!data_, "out of memory");
        memcpy(data_.get(), file.data(), file.size());
        loader_ = std::make_unique<::executorch::extension::BufferDataLoader>(data_.get(), file.size());
        auto program = et::Program::load(loader_.get());
        check(program.ok(), "a model can't be loaded");
        program_.emplace(std::move(*program));
        load("forward");
    }

    void load(const char* name) {
        const auto meta = program_->method_meta(name);
        check(meta.ok(), "a model lacks a method");
        Method& m = methods_[name];
        for (size_t i = 0; i < meta->num_memory_planned_buffers(); i++) {
            const size_t size = *meta->memory_planned_buffer_size(i);
            m.planned.push_back(std::make_unique<uint8_t[]>(size));
            m.spans.emplace_back(m.planned.back().get(), size);
        }
        m.memory = std::make_unique<et::HierarchicalAllocator>(et::Span<et::Span<uint8_t>>(m.spans.data(), m.spans.size()));
        m.manager = std::make_unique<et::MemoryManager>(&m.allocator, m.memory.get(), &m.temporary);
        auto method = program_->load_method(name, m.manager.get());
        check(method.ok(), "a model can't be prepared");
        m.method.emplace(std::move(*method));
    }

    int64_t input_size(size_t input, size_t dimension) const { return program_->method_meta("forward")->input_tensor_meta(input)->sizes()[dimension]; }

    std::vector<Output> run(std::vector<Input> inputs, const char* name = "forward") {
        Method& m = methods_.at(name);
        std::vector<std::vector<uint8_t>> orders;
        std::vector<std::vector<int32_t>> strides;
        std::vector<::executorch::aten::TensorImpl> tensors;
        tensors.reserve(inputs.size());
        for (size_t i = 0; i < inputs.size(); i++) {
            auto& shape = inputs[i].shape;
            auto& order = orders.emplace_back(shape.size());
            auto& stride = strides.emplace_back(shape.size(), 1);
            for (size_t d = 0; d < shape.size(); d++) order[d] = (uint8_t)d;
            for (size_t d = shape.size() - 1; d-- > 0;) stride[d] = stride[d + 1] * shape[d + 1];
            tensors.emplace_back(inputs[i].type, (ssize_t)shape.size(), shape.data(), inputs[i].data, order.data(), stride.data());
            check(m.method->set_input(::executorch::aten::Tensor(&tensors.back()), i) == et::Error::Ok, "a model refused its input");
        }
        check(m.method->execute() == et::Error::Ok, "a model failed");
        std::vector<Output> outputs;
        for (size_t i = 0; i < m.method->outputs_size(); i++) {
            const auto tensor = m.method->get_output(i).toTensor();
            Output& out = outputs.emplace_back();
            for (auto size : tensor.sizes()) out.shape.push_back(size);
            out.values.resize(tensor.numel());
            if (tensor.scalar_type() == ScalarType::Float) memcpy(out.values.data(), tensor.const_data_ptr<float>(), tensor.nbytes());
            else if (tensor.scalar_type() == ScalarType::Half) std::copy_n(tensor.const_data_ptr<::executorch::aten::Half>(), tensor.numel(), out.values.begin());
            else check(false, "a model answered in an unknown format");
        }
        return outputs;
    }
};

// CleverKeys' model, in ONNX format. ONNX Runtime is only loaded when it is used.
class OnnxModel {
    std::string data_;
    const OrtApi* api_ = nullptr;
    OrtEnv* env_ = nullptr;
    OrtSession* session_ = nullptr;
    OrtMemoryInfo* memory_ = nullptr;

    void ok(OrtStatus* status) const {
        if (!status) return;
        api_->ReleaseStatus(status);
        throw std::runtime_error("ONNX Runtime failed");
    }

public:
    OnnxModel(const char* path, int threads) : data_(read_file(path)) {
        wchar_t folder[32768];
        const std::wstring library = std::wstring(folder, GetCurrentDirectoryW(32768, folder)) + L"\\onnxruntime\\onnxruntime.dll";
        const HMODULE dll = LoadLibraryExW(library.c_str(), nullptr, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32);
        const auto base = dll ? (const OrtApiBase*(ORT_API_CALL*)())(void*)GetProcAddress(dll, "OrtGetApiBase") : nullptr;
        api_ = base ? base()->GetApi(ORT_API_VERSION) : nullptr;
        check(api_, "ONNX Runtime can't be loaded");
        OrtSessionOptions* options = nullptr;
        ok(api_->CreateEnv(ORT_LOGGING_LEVEL_FATAL, "gesture-engine", &env_));
        ok(api_->DisableTelemetryEvents(env_));
        ok(api_->CreateSessionOptions(&options));
        ok(api_->SetIntraOpNumThreads(options, threads));
        ok(api_->CreateSessionFromArray(env_, data_.data(), data_.size(), options, &session_));
        api_->ReleaseSessionOptions(options);
        ok(api_->CreateCpuMemoryInfo(OrtArenaAllocator, OrtMemTypeDefault, &memory_));
        data_ = {};
    }

    Output run(Floats& path, Floats& keys, std::array<bool, KEYS>& mask) {
        const char* names[] = {"features", "layout_keys", "layout_mask"};
        const char* wanted[] = {"log_emissions"};
        const int64_t path_shape[] = {1, 2, STEPS}, keys_shape[] = {1, KEYS, 2}, mask_shape[] = {1, KEYS};
        OrtValue *in[3] = {}, *out = nullptr;
        ok(api_->CreateTensorWithDataAsOrtValue(memory_, path.data(), path.size() * 4, path_shape, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in[0]));
        ok(api_->CreateTensorWithDataAsOrtValue(memory_, keys.data(), keys.size() * 4, keys_shape, 3, ONNX_TENSOR_ELEMENT_DATA_TYPE_FLOAT, &in[1]));
        ok(api_->CreateTensorWithDataAsOrtValue(memory_, mask.data(), mask.size(), mask_shape, 2, ONNX_TENSOR_ELEMENT_DATA_TYPE_BOOL, &in[2]));
        OrtStatus* status = api_->Run(session_, nullptr, names, in, 3, wanted, 1, &out);
        for (OrtValue* value : in) api_->ReleaseValue(value);
        ok(status);
        OrtTensorTypeAndShapeInfo* info = nullptr;
        size_t dimensions = 0, count = 0;
        void* values = nullptr;
        ok(api_->GetTensorTypeAndShape(out, &info));
        ok(api_->GetDimensionsCount(info, &dimensions));
        Output result;
        result.shape.resize(dimensions);
        ok(api_->GetDimensions(info, result.shape.data(), dimensions));
        ok(api_->GetTensorShapeElementCount(info, &count));
        api_->ReleaseTensorTypeAndShapeInfo(info);
        ok(api_->GetTensorMutableData(out, &values));
        result.values.assign((float*)values, (float*)values + count);
        api_->ReleaseValue(out);
        return result;
    }
};

// --- from a swipe to words -------------------------------------------------------

struct Point { double x, y; int64_t t; };

// Like numpy's interp: the value at "at" on the line through the points (x[i], y[i]).
static double interpolate(double at, const std::vector<double>& x, const std::vector<double>& y) {
    if (at >= x.back()) return y.back();
    if (at < x.front()) return y.front();
    const size_t i = std::upper_bound(x.begin(), x.end(), at) - x.begin() - 1;
    return (y[i + 1] - y[i]) / (x[i + 1] - x[i]) * (at - x[i]) + y[i];
}

// The swipe at an even 60 steps per second, then as 64 points. "shift" moves the bottom row to the right, and what is
// between it and the middle row by a part of that.
static Floats features(const std::vector<Point>& points, double shift) {
    std::vector<double> x, y, t;
    for (const Point& p : points) {
        y.push_back(p.y / HEIGHT);
        x.push_back(p.x / WIDTH + shift * std::clamp((y.back() - .5) * 3, 0., 1.));
        t.push_back(std::max(t.empty() ? 0. : t.back(), (double)(p.t - points[0].t)));
    }
    const int n = std::clamp((int)std::nearbyint(t.back() * 60 / 1000) + 1, 2, 100000);
    std::vector<double> steps(n), even_x(n), even_y(n);
    for (int i = 0; i < n; i++) {
        const double at = i == n - 1 ? t.back() : i * (t.back() / (n - 1));
        steps[i] = i;
        even_x[i] = interpolate(at, t, x);
        even_y[i] = interpolate(at, t, y);
    }
    Floats path(2 * STEPS);
    for (int i = 0; i < STEPS; i++) {
        const double at = i == STEPS - 1 ? n - 1 : i * ((n - 1.) / (STEPS - 1));
        path[i] = (float)std::clamp(interpolate(at, steps, even_x), 0., 1.);
        path[STEPS + i] = (float)std::clamp(interpolate(at, steps, even_y), 0., 1.);
    }
    return path;
}

class Engine {
    struct Form { std::string low; int frequency; std::string spelling; };
    std::unique_ptr<Model> encoder_, decoder_, context_;
    std::unique_ptr<OnnxModel> clever_;
    std::unordered_map<std::string, std::vector<Form>> forms_;  // letters -> ways to write them
    std::unordered_map<std::string, int> ids_, lower_ids_;
    Floats embeddings_, bias_, keys_ = Floats(KEYS * 2), windows_keys_;
    std::array<bool, KEYS> mask_{};
    std::optional<swipe_decoder::Trie> trie_;
    Floats state_;  // of the previous words, shared by the models within one swipe
    int64_t context_length_ = 0;
    Point start_{}, end_{};  // where the swipe started and ended
    double start_weight_ = START_WEIGHT;
    std::string details_;  // each model's own words, for --log

    // Each part may fail on its own; the others carry on without it.
    template <class F>
    static bool attempt(const char* part, F action) {
        try {
            action();
            return true;
        } catch (const std::exception& error) {
            fprintf(stderr, "%s failed: %s\n", part, error.what());
            fflush(stderr);
            return false;
        }
    }

    void load_context() {
        auto model = std::make_unique<Model>("models/chosen_planarian/context_lm.pte");
        context_length_ = model->input_size(0, 1);
        model->load("get_embeddings");
        auto out = model->run({}, "get_embeddings");
        embeddings_ = std::move(out.at(0).values);
        bias_ = std::move(out.at(1).values);
        std::string text = read_file("models/chosen_planarian/vocab.txt");
        std::erase(text, '\r');
        if (text.ends_with('\n')) text.pop_back();
        int id = 0;
        for (const std::string& word : split(text, '\n')) {
            ids_[word] = ++id;
            lower_ids_.try_emplace(lower(word), id);
        }
        context_ = std::move(model);
    }

    void load_words() {
        const std::string text = read_file("en.combined");
        constexpr std::string_view start = " word=", middle = ",f=";
        for (size_t at = 0, end; at < text.size(); at = end + 1) {
            end = std::min(text.find('\n', at), text.size());
            const std::string_view line(text.data() + at, end - at);
            const size_t comma = line.find(',');
            if (!line.starts_with(start) || comma == line.npos || comma == start.size() || line.substr(comma, 3) != middle) continue;
            const std::string word(line.substr(start.size(), comma - start.size()));
            const int frequency = atoi(line.data() + comma + 3);
            std::string low = lower(word);
            const std::string key = letters(low);
            if (key.empty()) continue;
            auto& forms = forms_[key];
            const auto known = std::find_if(forms.begin(), forms.end(), [&](const Form& f) { return f.low == low; });
            if (known == forms.end()) forms.push_back({std::move(low), frequency, word});
            else if (frequency > known->frequency) known->frequency = frequency, known->spelling = word;
        }
        for (auto& [key, forms] : forms_) std::stable_sort(forms.begin(), forms.end(), [](const Form& a, const Form& b) { return a.frequency > b.frequency; });
        trie_ = swipe_decoder::load_trie_simple("en.combined");
        check(trie_.has_value(), "the word list can't be loaded");
    }

    int id(const std::string& word) const {
        if (const auto found = ids_.find(word); found != ids_.end()) return found->second;
        const auto found = lower_ids_.find(lower(word));
        return found == lower_ids_.end() ? 0 : found->second;
    }

    double context_score(const std::vector<std::string>& context, const std::string& word) {
        const size_t size = embeddings_.size() / bias_.size();
        if (state_.empty()) {
            const size_t count = std::min<size_t>(context.size(), context_length_);
            std::vector<int64_t> ids(context_length_), zeros(context_length_ * 2);
            for (size_t i = 0; i < count; i++) ids[i] = id(context[context.size() - count + i]);
            const auto out = context_->run({{ScalarType::Long, {1, (int)context_length_}, ids.data()}, {ScalarType::Long, {1, (int)context_length_, 2}, zeros.data()}});
            const auto begin = out.at(0).values.begin() + (count - 1) * size;
            state_.assign(begin, begin + size);
        }
        const int i = id(word);
        if (i <= 0 || i >= (int)bias_.size()) return -20;
        float sum = 0;
        for (size_t d = 0; d < size; d++) sum += embeddings_[i * size + d] * state_[d];
        return sum + bias_[i];
    }

    // How far, in keys, squared, a point is from a letter.
    double distance(const Point& point, char letter) const {
        const double x = (point.x / WIDTH - windows_keys_[2 * (letter - 'a')]) * 10, y = (point.y / HEIGHT - windows_keys_[2 * (letter - 'a') + 1]) * 3 * .7;
        return std::min(END_LIMIT, x * x + y * y);
    }

    double ends_score(char first, char last) const {
        return -start_weight_ * distance(start_, first) - END_WEIGHT * distance(end_, last);
    }

    // probabilities: steps * CLASSES
    Scores words(const Floats& probabilities, const std::vector<std::string>& context, const Weights& weights) {
        const float* w = context.empty() ? weights.no_context : weights.with_context;
        swipe_decoder::ScoringParams scoring{};
        scoring.gamma = w[0], scoring.lambda = w[1], scoring.beta = w[2], scoring.gamma_prune = w[3], scoring.beta_prune = w[4];
        const int steps = (int)probabilities.size() / CLASSES;
        swipe_decoder::TrieBeamSearch search(100, scoring, LETTERS);
        Floats times(steps);
        for (int i = 0; i < steps; i++) times[i] = (float)i;
        std::vector<swipe_decoder::DecodedWord> found;
        search.decode_with_scores_multi(trie_->itrie(), found, probabilities.data(), times.data(), steps, nullptr, nullptr, 0, 1.f, 100);
        search.finish_decode(found, context.empty() ? 60 : 200);
        Scores result;
        const auto add = [&](const std::string& word, double score) { result.best(word, context.empty() ? score : score + weights.alpha * context_score(context, word)); };
        for (const auto& decoded : found) {
            const std::string key = letters(lower(decoded.word));
            const auto forms = forms_.find(key);
            if (forms == forms_.end()) continue;
            const double base = decoded.final_score + ends_score(key.front(), key.back());
            int rank = 0;
            for (const Form& form : forms->second)
                if (form.low == key || form.low.find('\'') != std::string::npos) {
                    if (!rank || form.frequency >= 60) add(form.spelling, base - .0001 * rank);
                    rank++;
                }
            if (!rank) add(forms->second[0].spelling, base);
        }
        return result;
    }

    Scores futo(Floats& path, const std::vector<std::string>& context) {
        const auto out = encoder_->run({{ScalarType::Float, {1, 2, STEPS}, path.data()}, {ScalarType::Float, {1, KEYS, 2}, keys_.data()}, {ScalarType::Bool, {1, KEYS}, mask_.data()}});
        const size_t steps = out.at(0).shape.at(1), classes = out[0].shape.at(2), extra = out.at(1).shape.at(2);
        check(classes > KEYS && out.at(2).values.size() == steps, "a model answered in an unknown shape");
        Floats joined;
        joined.reserve(steps * (CLASSES + extra + 1));
        for (size_t i = 0; i < steps; i++) {
            const float *emissions = &out[0].values[i * classes], *coefficients = &out[1].values[i * extra];
            joined.insert(joined.end(), emissions, emissions + LETTERS);
            joined.push_back(emissions[KEYS]);
            joined.insert(joined.end(), coefficients, coefficients + extra);
            joined.push_back(out[2].values[i]);
        }
        const auto decoded = decoder_->run({{ScalarType::Float, {1, (int)steps, (int)(CLASSES + extra + 1)}, joined.data()}});
        check(decoded.at(0).shape.back() == CLASSES, "a model answered in an unknown shape");
        return words(decoded[0].values, context, FUTO);
    }

    // CleverKeys' encoder takes the same inputs as FUTO's. It works better with the real key positions; FUTO's decoder
    // only knows the phone layout, so for FUTO the swipe is adapted instead.
    Scores clever(Floats& path, const std::vector<std::string>& context) {
        const Output out = clever_->run(path, windows_keys_, mask_);
        const size_t classes = out.shape.back();
        check(classes > KEYS, "a model answered in an unknown shape");
        Floats probabilities;
        for (size_t at = 0; at < out.values.size(); at += classes) {
            probabilities.insert(probabilities.end(), &out.values[at], &out.values[at] + LETTERS);
            probabilities.push_back(out.values[at + KEYS]);
        }
        return words(probabilities, context, ENCODER_ONLY);
    }

    // Adds up each engine's score relative to its own best word. A word an engine didn't offer costs the most.
    static std::vector<std::string> blend(const std::vector<Scores>& slates) {
        constexpr double WORST = -12;
        std::vector<std::pair<std::string, double>> totals;
        std::unordered_map<std::string, size_t> at;
        std::vector<Scores> lowered;
        for (const Scores& slate : slates) {
            if (slate.list.empty()) continue;
            double best = slate.list[0].second;
            for (const auto& [word, score] : slate.list) best = std::max(best, score);
            Scores& low = lowered.emplace_back();
            for (const auto& [word, score] : slate.list) {
                const std::string key = lower(word);
                if (at.try_emplace(key, totals.size()).second) totals.emplace_back(word, 0);
                low.best(key, std::max(score - best, WORST));
            }
        }
        for (const auto& [key, i] : at)
            for (const Scores& slate : lowered) {
                const auto found = slate.at.find(key);
                totals[i].second += found == slate.at.end() ? WORST : slate.list[found->second].second;
            }
        std::stable_sort(totals.begin(), totals.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        std::vector<std::string> words;
        for (size_t i = 0; i < std::min<size_t>(totals.size(), 8); i++) words.push_back(totals[i].first);
        return words;
    }

    void describe(const char* name, const Scores& scores) {
        auto best = scores.list;
        std::stable_sort(best.begin(), best.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        details_ += std::string(details_.empty() ? "" : "; ") + name + ":";
        for (size_t i = 0; i < std::min<size_t>(best.size(), 5); i++) {
            char score[32];
            snprintf(score, sizeof(score), " %.2f", best[i].second);
            details_ += " " + best[i].first + score;
        }
    }

public:
    const std::string& details() const { return details_; }

    Engine(const std::string& wanted, int threads) {
        const auto engines = split(wanted, ',');
        const auto want = [&](const char* name) { return std::find(engines.begin(), engines.end(), name) != engines.end(); };
        for (int i = 0; i < LETTERS; i++) {
            const char c = (char)('a' + i);
            keys_[2 * i] = KEY_X[i];
            keys_[2 * i + 1] = strchr("qwertyuiop", c) ? 1 / 6.f : strchr("asdfghjkl", c) ? .5f : 5 / 6.f;
            mask_[i] = true;
        }
        windows_keys_ = keys_;
        for (const char c : std::string_view("zxcvbnm")) windows_keys_[2 * (c - 'a')] -= BOTTOM_ROW_SHIFT;
        if (want("futo") && !attempt("FUTO", [&] {
                auto encoder = std::make_unique<Model>("models/honorable_sturgeon/model_fp32.pte");
                decoder_ = std::make_unique<Model>("models/magic_macaw/model_fp32.pte");
                encoder_ = std::move(encoder);
            })) encoder_ = nullptr;
        if (want("cleverkeys")) attempt("CleverKeys", [&] { clever_ = std::make_unique<OnnxModel>("models/cleverkeys/ctc_swipe_encoder.onnx", threads); });
        check(encoder_ || clever_, "no model could be loaded");
        attempt("Context", [&] { load_context(); });
        load_words();
    }

    std::vector<std::string> answer(const std::string& request, const Calibration& calibration = {}) {
        const auto lines = split(request, '\n');
        check(lines.size() > 2 && lines[0].starts_with("engines="), "unknown request");
        const auto engines = split(lines[0].substr(8, lines[0].find(' ') - 8), ',');
        const auto want = [&](const char* name) { return std::find(engines.begin(), engines.end(), name) != engines.end(); };
        std::vector<Point> points;
        for (const std::string& text : split(lines[1], ' ')) {
            Point p;
            if (sscanf(text.c_str(), "%lf,%lf,%lld", &p.x, &p.y, &p.t) != 3) continue;
            calibration.apply(p.x, p.y);
            points.push_back(p);
        }
        if (points.size() < 2 || points.size() > 4096) return {};
        std::vector<std::string> context;
        if (context_)
            for (std::string& word : split(lines[2], '\t'))
                if (!word.empty()) context.push_back(std::move(word));
        state_.clear();
        start_ = points.front(), end_ = points.back();
        double length = 0;
        for (size_t i = 1; i < points.size(); i++) length += std::hypot(points[i].x - points[i - 1].x, points[i].y - points[i - 1].y);
        const double straight = length ? std::hypot(end_.x - start_.x, end_.y - start_.y) / length : 0;
        start_weight_ = START_WEIGHT + (START_WEIGHT_STRAIGHT - START_WEIGHT) * std::clamp((straight - BENT) / (STRAIGHT - BENT), 0., 1.);
        Floats path = features(points, BOTTOM_ROW_SHIFT + EXTRA_SHIFT), windows_path = features(points, EXTRA_SHIFT);
        std::vector<Scores> slates;
        details_.clear();
        if (encoder_ && want("futo")) attempt("FUTO", [&] { slates.push_back(futo(path, context)); describe("futo", slates.back()); });
        if (clever_ && want("cleverkeys")) attempt("CleverKeys", [&] { slates.push_back(clever(windows_path, context)); describe("cleverkeys", slates.back()); });
        if (std::all_of(slates.begin(), slates.end(), [](const Scores& s) { return s.list.empty(); })) return {};
        if (want("swiftkey")) {
            Scores& native = slates.emplace_back();
            for (size_t i = 3; i < lines.size(); i++) {
                const size_t tab = lines[i].find('\t');
                if (tab == std::string::npos || tab + 1 == lines[i].size() || lines[i].find(' ') < tab) continue;
                native.best(lines[i].substr(0, tab), -atoi(lines[i].c_str() + tab + 1) / 31.75 * std::log(10.));
            }
        }
        return blend(slates);
    }
};

// --- named pipe --------------------------------------------------------------------

static std::string quoted(const std::string& text) {
    std::string out = "\"";
    for (char c : text) {
        char code[8];
        if (c == '"' || c == '\\') out += '\\', out += c;
        else if ((unsigned char)c < 32) snprintf(code, sizeof(code), "\\u%04x", c), out += code;
        else out += c;
    }
    return out + '"';
}

// Adds where the swipe started and ended to calibration.txt, for ui/Calibration.cs.
static void note_ends(const std::string& request, const std::string& layout) {
    std::string points = split(request + "\n", '\n').at(1);
    points.erase(points.find_last_not_of(' ') + 1);  // the connector ends every point with a space
    double x[2], y[2];
    if (sscanf(points.c_str(), "%lf,%lf", &x[0], &y[0]) != 2 || sscanf(points.c_str() + points.rfind(' ') + 1, "%lf,%lf", &x[1], &y[1]) != 2) return;
    if (FILE* file = fopen("calibration.txt", "ab")) {
        fprintf(file, "%s %g %g %g %g\n", layout.c_str(), x[0], y[0], x[1], y[1]);
        fclose(file);
    }
}

static int serve(Engine& engine, const std::wstring& name, FILE* log) {
    // Message pipe, one client at a time, this PC only. FIRST_PIPE_INSTANCE makes a second copy fail.
    const HANDLE pipe = CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                                         PIPE_TYPE_MESSAGE | PIPE_READMODE_MESSAGE | PIPE_REJECT_REMOTE_CLIENTS, 1, 65536, 65536, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) {
        fputs("Another copy is already running.\n", stderr);
        return 1;
    }
    const Layout layout;
    std::string data(65536, '\0');
    for (DWORD done;; DisconnectNamedPipe(pipe)) {
        if (!ConnectNamedPipe(pipe, nullptr) && GetLastError() != ERROR_PIPE_CONNECTED) continue;
        if (!ReadFile(pipe, data.data(), (DWORD)data.size(), &done, nullptr)) continue;
        try {
            const auto start = std::chrono::steady_clock::now();
            const std::string request = data.substr(0, done);
            std::string reply;
            const std::string shown = layout.name();
            const auto measured = Calibration::of(shown);
            const Calibration calibration = measured.value_or(Calibration());
            if (calibrating()) note_ends(request, shown);
            // An empty reply leaves SwiftKey's words alone: without a calibration the models could read the swipe wrongly.
            if (measured) for (const std::string& word : engine.answer(request, calibration)) reply += (reply.empty() ? "" : "\n") + word;
            WriteFile(pipe, reply.data(), (DWORD)reply.size(), &done, nullptr);
            FlushFileBuffers(pipe);
            if (!log) continue;
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
            fprintf(log, "{\"time\": %lld, \"ms\": %lld, \"request\": %s, \"reply\": %s, \"models\": %s, \"layout\": %s, \"calibration\": \"%g %g %g %g %g %g\"}\n", (long long)time(nullptr), (long long)ms, quoted(request).c_str(), quoted(reply).c_str(), quoted(measured ? engine.details() : "not calibrated").c_str(),
                    quoted(shown).c_str(), calibration.scale_x, calibration.row[0], calibration.row[1], calibration.row[2], calibration.scale_y, calibration.y);
            fflush(log);
        } catch (const std::exception& error) {  // a bad request must not end the session
            fprintf(stderr, "Skipped a swipe: %s\n", error.what());
            fflush(stderr);
        }
    }
}

// Notes the settings that may change where the keys are.
static FILE* open_log(const std::string& version) {
    FILE* log = fopen("debug.log", "ab");
    if (!log) return nullptr;
    fseek(log, 0, SEEK_END);
    if (ftell(log) > 50'000'000) log = freopen("debug.log", "wb", log);
    if (!log) return nullptr;
    fprintf(log, "{\"time\": %lld, \"version\": %s", (long long)time(nullptr), quoted(version).c_str());
    for (const char* name : {"UserKeyboardScalingFactor", "KeyboardLayoutPreference", "TouchKeyboardLayoutPreference", "KeyLabelSize", "EdgeTargetDockedState"}) {
        DWORD value = 0, size = sizeof(value);
        if (!RegGetValueA(HKEY_CURRENT_USER, R"(Software\Microsoft\TabletTip\1.7)", name, RRF_RT_REG_DWORD, nullptr, &value, &size)) fprintf(log, ", \"%s\": %lu", name, value);
    }
    fprintf(log, ", \"screen\": \"%dx%d\"}\n", GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN));
    fflush(log);
    return log;
}

int wmain(int count, wchar_t** arguments) {
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    std::map<std::wstring, std::wstring> options;
    for (int i = 1; i < count; i++) {
        const std::wstring argument = arguments[i];
        const size_t equals = argument.find(L'=');
        options[argument.substr(0, equals)] = equals == std::wstring::npos ? L"" : argument.substr(equals + 1);
    }
    // Relative paths from here on: the word list's loader can't open paths with letters outside the system's code page.
    if (options.contains(L"--data") && !SetCurrentDirectoryW(options[L"--data"].c_str())) return 2;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    std::string engines;
    for (wchar_t c : options[L"--engines"]) engines += (char)c;
    const int threads = std::clamp((int)std::thread::hardware_concurrency(), 1, 4);
    try {
        et::runtime_init();
        check(register_operations(), "the operations can't be registered");
        ::executorch::extension::threadpool::get_threadpool()->_unsafe_reset_threadpool(threads);
        Engine engine(engines.empty() ? "futo,cleverkeys" : engines, threads);
        engine.answer("engines=futo,cleverkeys\n120,110,0 30,67,150 210,110,300\nYou");  // the first swipe is slow
        return serve(engine, options[L"--pipe"], options.contains(L"--log") ? open_log(std::string(options[L"--log"].begin(), options[L"--log"].end())) : nullptr);
    } catch (const std::exception& error) {
        fprintf(stderr, "%s\n", error.what());
        return 3;
    }
}
