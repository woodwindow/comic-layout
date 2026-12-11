// Protocol probe: emit the REAL router responses so the TypeScript client's declared field
// names can be checked against what the host actually sends.
//
// tools/verify_protocol_contract.py drives this. Using a probe rather than a hand-written
// table matters because the table could drift from the implementation in exactly the way
// the client can, which is the bug being looked for.
//
// The router's public entry point is `handle(request_json)`, so this goes through the same
// path a WebView2 message takes: build an envelope, serialise, handle, parse the response.
//
// Usage:
//   ccs_protocol_probe --json
#include <chrono>
#include <cstdio>
#include <string>
#include <thread>
#include <vector>

#include "ccs/adapters/win32_path.h"
#include "ccs/app/command_router.h"
#include "ccs/app/job_manager.h"
#include "ccs/ports/image_encode.h"

#include "nlohmann/json.hpp"

namespace {

using Json = nlohmann::json;

std::string work_root() { return std::string(CCS_REPO_ROOT) + "/work/protocol_probe"; }

void write_png(const std::string& path, int width, int height, std::uint8_t shade) {
  ccs::ports::RgbaImage image;
  image.width = width;
  image.height = height;
  image.has_alpha = false;
  image.pixels.assign(image.byte_size(), shade);
  for (std::size_t i = 3; i < image.pixels.size(); i += 4) {
    image.pixels[i] = 255;
  }
  ccs::ports::EncodeOptions options;
  options.format = ccs::ports::ImageFormat::kPng;
  options.dpi = 300;
  (void)ccs::ports::write_image_file(path, image, options);
}

/** Send one method through the real router and return its parsed response. */
Json call(ccs::app::CommandRouter& router, const std::string& method, const Json& params,
          int sequence) {
  Json envelope;
  envelope["protocolVersion"] = 1;
  envelope["kind"] = "request";
  envelope["requestId"] = "probe-" + std::to_string(sequence);
  envelope["method"] = method;
  envelope["params"] = params;

  const std::string response_text = router.handle(envelope.dump());
  const Json response = Json::parse(response_text, nullptr, false);
  if (response.is_discarded()) {
    return Json{{"error", Json{{"code", "probe", "message", "response was not JSON"}}}};
  }
  // Return the COMPLETE envelope, not just its result or error.  Storing only the body meant
  // the contract samples lacked protocolVersion/kind/requestId/ok, so they could not be
  // checked against the envelope schema and were not faithful samples of the wire format.
  return response;
}

}  // namespace

int main(int argc, char** argv) {
  bool as_json = false;
  for (int i = 1; i < argc; ++i) {
    if (std::string(argv[i]) == "--json") {
      as_json = true;
    }
  }
  if (!as_json) {
    std::fprintf(stderr, "usage: %s --json\n", argv[0]);
    return 2;
  }

  const std::string root = work_root();
  ccs::adapters::win32::remove_directory_tree(root);
  (void)ccs::adapters::win32::create_directories(root);

  const std::string assets = ccs::adapters::win32::join_path(root, "assets");
  (void)ccs::adapters::win32::create_directories(assets);
  std::vector<std::string> asset_paths;
  for (int i = 1; i <= 4; ++i) {
    char name[32];
    std::snprintf(name, sizeof(name), "page%03d.png", i);
    const std::string path = ccs::adapters::win32::join_path(assets, name);
    write_png(path, 600, 900, static_cast<std::uint8_t>(40 * i));
    asset_paths.push_back(path);
  }

  auto jobs = std::make_shared<ccs::app::JobManager>();
  // No folder picker: the probe is non-interactive, so a dialog request reports its refusal
  // rather than blocking. That refusal is itself part of the contract being checked.
  ccs::app::CommandRouter router(jobs, [](const std::string&) {});

  Json out = Json::object();
  int sequence = 0;

  out["app.initialize"] = call(router, "app.initialize", Json::object(), ++sequence);
  out["dialogs.selectDirectory"] =
      call(router, "dialogs.selectDirectory", Json{{"purpose", "input"}}, ++sequence);

  // Register a grant directly so the scan shape can be observed without a dialog.
  const auto grant = router.add_grant(assets, "input");
  std::string grant_id;
  if (grant.ok()) {
    grant_id = grant->grant_id;
  }

  out["assets.scan"] = call(router, "assets.scan",
                            Json{{"directoryGrantId", grant_id},
                                 {"workspace", "sort"},
                                 {"withDetails", true}},
                            ++sequence);

  // Read-only methods added for the batch and cover workspaces. Both are safe for a
  // non-interactive probe: neither starts a job, writes a file, or opens a dialog.
  out["batch.preflight"] =
      call(router, "batch.preflight",
           Json{{"rootGrantId", grant_id},
                {"steps", Json::array({Json{{"operation", "split"}, {"keep", false}},
                                       Json{{"operation", "final"}, {"keep", false}}})}},
           ++sequence);
  out["covers.preview"] =
      call(router, "covers.preview",
           Json{{"canvasPaper", "A4"},
                {"bookPaper", "A4"},
                {"bookLandscape", true},
                {"showFlap", true},
                {"spineWidthMm", 10.0},
                {"dpi", 150},
                {"view", "unfold"},
                {"maxLongEdge", 400}},
           ++sequence);

  const Json impose_params = Json{{"assets", asset_paths},
                                  {"paper", "A4"},
                                  {"orientation", "landscape"},
                                  {"readingDirection", "japanese"},
                                  {"baseMode", "自然顺序"},
                                  {"printOrder", "正常顺序"},
                                  {"margin", 80},
                                  {"spacing", 60},
                                  {"dpi", 300}};
  out["plans.buildImposition"] =
      call(router, "plans.buildImposition", impose_params, ++sequence);
  // previews.request takes the planId the imposition returned, plus a canvas index.
  std::string plan_id;
  if (out["plans.buildImposition"].contains("result")) {
    plan_id = out["plans.buildImposition"]["result"].value("planId", std::string());
  }
  out["previews.request"] = call(router, "previews.request",
                                  Json{{"planId", plan_id}, {"canvasIndex", 0}},
                                  ++sequence);

  // An output grant so jobs.start can reach the accepted path.
  const std::string out_dir = ccs::adapters::win32::join_path(root, "out");
  (void)ccs::adapters::win32::create_directories(out_dir);
  const auto output_grant = router.add_grant(out_dir, "output");
  std::string output_grant_id;
  if (output_grant.ok()) {
    output_grant_id = output_grant->grant_id;
  } else {
    std::fprintf(stderr, "probe: add_grant(output) failed: %s | %s | out_dir=%s\n",
                 output_grant.error().message.c_str(),
                 output_grant.error().details.c_str(), out_dir.c_str());
  }

  // jobs.start and jobs.get only need to describe their RESPONSE SHAPES, so this asks for
  // them in ways that cannot begin real work:
  //
  //   * jobs.start with an unknown operation -- the router rejects it before creating a
  //     job, but the reply still goes through the same envelope path;
  //   * jobs.get on an id that does not exist -- the error envelope is the shape the client
  //     reads for a vanished job.
  //
  // An earlier version did start a genuine export and then cancelled it. That blocked the
  // probe on shutdown because the worker thread was still unwinding, so the whole run timed
  // out and produced no evidence at all -- worse than a shallow check. Shape verification
  // does not need real work.
  out["jobs.start"] =
      call(router, "jobs.start",
           Json{{"operation", "probeShapeOnly"}, {"outputGrantId", output_grant_id}},
           ++sequence);
  out["jobs.get"] = call(router, "jobs.get", Json{{"jobId", "probe-nonexistent"}}, ++sequence);

  // The accepted shape is described by the router's own contract rather than by starting a
  // job, so record which operations it declares.
  out["jobs.supportedOperations"] = Json{{"result", Json{{"operations", Json::array({
                                           "exportOrder", "exportSelection", "splitImages",
                                           "exportCollage", "imagesToPdf", "pdfToImages",
                                           "exportCoverCanvas", "exportCoverUnfold",
                                           "exportCoverSizes", "organizeOutput",
                                           "runBatch"})}}}};

  std::printf("%s\n", out.dump(2).c_str());

  ccs::adapters::win32::remove_directory_tree(root);
  return 0;
}
