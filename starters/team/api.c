#include "app.h"

static bare_response *input_error(bare_request *request, bare_status status,
                                  const bare_validation *errors)
{
    return status == BARE_BAD_INPUT ? bare_validation_error(request, errors)
                                    : bare_error(request, status);
}

static bare_response *issue_reply(bare_request *request, const issue_record *issue,
                                  const bare_write_result *receipt)
{
    bare_str revision = app_string(issue->revision);
    bare_response *response;
    if (receipt && receipt->length > 32) {
        revision = (bare_str){receipt->bytes, 32};
        response = bare_reply(request, 200, "application/json",
            (bare_str){receipt->bytes + 32, receipt->length - 32});
    } else {
        response = bare_json(request, &issue_output_spec, &issue->value);
    }
    if (bare_response_revision(response, revision) != BARE_OK ||
        (receipt && receipt->replayed && bare_response_header(response, "Idempotency-Replayed", "true") != BARE_OK))
        return bare_error(request, BARE_INTERNAL);
    return response;
}

bare_response *issues_api_show(bare_request *request)
{
    issue_show_input input;
    bare_validation errors;
    bare_status status = issue_show_input_bind_checked(request, &input, &errors);
    if (status != BARE_OK) return input_error(request, status, &errors);
    issue_record issue;
    status = issues_read_visible(bare_request_app_context(request), request,
                                 bare_request_actor(request), &input, &issue);
    return status == BARE_OK ? issue_reply(request, &issue, NULL)
                             : bare_error(request, status);
}

bare_response *issues_api_list(bare_request *request)
{
    issue_list_input input;
    bare_validation errors;
    bare_status status = issue_list_input_bind_checked(request, &input, &errors);
    if (status != BARE_OK) return input_error(request, status, &errors);
    issue_record issues[50];
    size_t count = 0;
    status = issues_list_visible(bare_request_app_context(request), request,
                                 bare_request_actor(request), &input, issues, 50, &count, NULL);
    if (status != BARE_OK) return bare_error(request, status);
    issue_output output[50];
    for (size_t i = 0; i < count; ++i) output[i] = issues[i].value;
    return bare_json_list(request, &issue_output_spec, output, count);
}

bare_response *issues_api_update(bare_request *request)
{
    issue_update_json body;
    bare_validation errors;
    bare_status status = issue_update_json_bind_checked(request, &body, &errors);
    if (status != BARE_OK) return input_error(request, status, &errors);
    issue_update_input input = {.workspace_id = body.workspace_id, .issue_id = body.issue_id,
        .title = body.title, .private = body.private, .has_private = body.has_private};
    issue_record issue;
    bare_write_result receipt;
    status = issues_update(bare_request_app_context(request), request,
                           bare_request_actor(request), &input, &issue, &receipt);
    return status == BARE_OK ? issue_reply(request, &issue, &receipt)
                             : bare_error(request, status);
}

bare_response *issues_api_create(bare_request *request)
{
    issue_create_json body;
    bare_validation errors;
    bare_status status = issue_create_json_bind_checked(request, &body, &errors);
    if (status != BARE_OK) return input_error(request, status, &errors);
    issue_create_input input = {.workspace_id = body.workspace_id, .issue_id = body.issue_id,
        .title = body.title, .private = body.private, .has_private = body.has_private};
    issue_record issue;
    bare_write_result receipt;
    status = issues_create(bare_request_app_context(request), request,
                           bare_request_actor(request), &input, &issue, &receipt);
    return status == BARE_OK ? issue_reply(request, &issue, &receipt)
                             : bare_error(request, status);
}

bare_response *issues_api_delete(bare_request *request)
{
    issue_show_input input;
    bare_validation errors;
    bare_status status = issue_show_input_bind_checked(request, &input, &errors);
    if (status != BARE_OK) return input_error(request, status, &errors);
    bare_write_result receipt;
    status = issues_delete(bare_request_app_context(request), request,
                           bare_request_actor(request), &input, (bare_str){0}, &receipt);
    health_output output = {.status = BARE_STR("deleted")};
    if (status != BARE_OK) return bare_error(request, status);
    bare_response *response = bare_json(request, &health_output_spec, &output);
    if (receipt.replayed && bare_response_header(response, "Idempotency-Replayed", "true") != BARE_OK)
        return bare_error(request, BARE_INTERNAL);
    return response;
}
