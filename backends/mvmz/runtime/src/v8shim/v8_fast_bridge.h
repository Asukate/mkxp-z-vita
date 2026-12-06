#pragma once
// Internal V8 bridge exposed by quickjs_v8.cc to v8_fast_runtime.cc.
// Only compiled when JS_ENGINE=V8.

#include "quickjs.h"
#include "v8.h"

namespace v8bridge {

v8::Isolate *isolate();
v8::Local<v8::Context> context(JSContext *ctx);
v8::Local<v8::Value> toLocal(JSValueConst v);
void *getOpaque(v8::Local<v8::Object> obj, JSClassID class_id);
v8::Local<v8::Object> newClassObject(JSContext *ctx, JSClassID class_id, void *opaque);

} // namespace v8bridge
