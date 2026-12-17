// Package main is a Go-written ext C-shared guest used to prove the Zig host
// can load and invoke a Go plugin. It is a test fixture, not a production driver.
package main

/*
#include <stdint.h>
#include <string.h>
*/
import "C"

import (
	"encoding/json"
	"sync"
	"unsafe"
)

const descriptor = `{"apiVersion":"ext.plugin/v1","identity":{"id":"kvlite.plugin","revision":"v1","version":""},"contracts":[{"name":"kvlite.kv","version":"v1","operations":[{"name":"get","surface":"observation","progress":false},{"name":"put","surface":"mutation","progress":false},{"name":"delete","surface":"mutation","progress":false},{"name":"scan","surface":"observation","progress":false},{"name":"multi_get","surface":"observation","progress":false},{"name":"multi_put","surface":"mutation","progress":false},{"name":"health","surface":"observation","progress":false}]}],"reverse":[]}`

var store = struct {
	sync.Mutex
	values map[string]string
}{values: make(map[string]string)}

//export ext_plugin_abi_version
func ext_plugin_abi_version() C.uint { return 1 }

//export ext_plugin_open
func ext_plugin_open() C.ulonglong { return 1 }

func writeResponse(body []byte, output *C.uchar, capacity C.uint, outputLen *C.uint) C.uint {
	if output == nil || outputLen == nil || len(body) == 0 || len(body) > int(capacity) {
		return 3
	}
	C.memcpy(unsafe.Pointer(output), unsafe.Pointer(&body[0]), C.size_t(len(body)))
	*outputLen = C.uint(len(body))
	return 0
}

//export ext_plugin_call
func ext_plugin_call(handle C.ulonglong, op C.uint, input *C.uchar, inputLen C.uint, output *C.uchar, capacity C.uint, outputLen *C.uint) C.uint {
	if outputLen == nil || handle != 1 {
		return 1
	}
	*outputLen = 0
	if op == 1 {
		return writeResponse([]byte(descriptor), output, capacity, outputLen)
	}
	if op != 2 || input == nil || inputLen > 1<<20 {
		return 1
	}
	var request struct {
		ID        string          `json:"id"`
		Operation string          `json:"operation"`
		Payload   json.RawMessage `json:"payload"`
	}
	if json.Unmarshal(C.GoBytes(unsafe.Pointer(input), C.int(inputLen)), &request) != nil {
		return 1
	}
	var payload struct {
		Key   string `json:"key"`
		Value string `json:"value"`
	}
	if len(request.Payload) != 0 && json.Unmarshal(request.Payload, &payload) != nil {
		return 1
	}
	var result any
	switch request.Operation {
	case "health":
		result = map[string]any{"status": "healthy", "ready": true}
	case "put":
		store.Lock()
		store.values[payload.Key] = payload.Value
		store.Unlock()
		result = map[string]any{"ok": true}
	case "get":
		store.Lock()
		value, found := store.values[payload.Key]
		store.Unlock()
		result = map[string]any{"value": value, "found": found}
	case "delete":
		store.Lock()
		_, found := store.values[payload.Key]
		delete(store.values, payload.Key)
		store.Unlock()
		result = map[string]any{"ok": true, "existed": found}
	default:
		return 1
	}
	response, err := json.Marshal(struct {
		APIVersion string `json:"apiVersion"`
		ID         string `json:"id"`
		Payload    any    `json:"payload"`
		Error      any    `json:"error"`
	}{"ext.plugin/v1", request.ID, result, nil})
	if err != nil {
		return 3
	}
	return writeResponse(response, output, capacity, outputLen)
}

//export ext_plugin_close
func ext_plugin_close(handle C.ulonglong) {
	if handle == 1 {
		store.Lock()
		store.values = make(map[string]string)
		store.Unlock()
	}
}

func main() {}
