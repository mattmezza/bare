#include "app.h"

bare_response *issues_api_show(bare_request *request)
{
    issue_show_input input;
    bare_status status = issue_show_input_bind(request, &input);
    if (status != BARE_OK) return bare_error(request, status);
    issue_record issue;
    status = issues_read_visible(bare_request_app_context(request), request,
                                 bare_request_actor(request), &input, &issue);
    return status == BARE_OK ? bare_json(request, &issue_output_spec, &issue.value)
                             : bare_error(request, status);
}

bare_response *issues_api_list(bare_request *request)
{
    issue_list_input input;
    bare_status status = issue_list_input_bind(request, &input);
    if (status != BARE_OK) return bare_error(request, status);
    issue_record issues[50];
    size_t count = 0;
    status = issues_list_visible(bare_request_app_context(request), request,
                                 bare_request_actor(request), &input, issues, 50, &count);
    if (status != BARE_OK) return bare_error(request, status);
    issue_output output[50];
    for (size_t i = 0; i < count; ++i) output[i] = issues[i].value;
    return bare_json_list(request, &issue_output_spec, output, count);
}

bare_response *issues_api_update(bare_request *request)
{
    issue_update_json body;
    bare_status status = issue_update_json_bind(request, &body);
    if (status != BARE_OK) return bare_error(request, status);
    issue_update_input input = {.workspace_id = body.workspace_id, .issue_id = body.issue_id,
        .title = body.title, .private = body.private, .has_private = body.has_private};
    issue_record issue;
    status = issues_update(bare_request_app_context(request), request,
                           bare_request_actor(request), &input, &issue);
    return status == BARE_OK ? bare_json(request, &issue_output_spec, &issue.value)
                             : bare_error(request, status);
}

bare_response *issues_api_create(bare_request *request)
{
    issue_create_json body;
    bare_status status = issue_create_json_bind(request, &body);
    if (status != BARE_OK) return bare_error(request, status);
    issue_create_input input = {.workspace_id = body.workspace_id, .issue_id = body.issue_id,
        .title = body.title, .private = body.private, .has_private = body.has_private};
    issue_record issue;
    status = issues_create(bare_request_app_context(request), request,
                           bare_request_actor(request), &input, &issue);
    return status == BARE_OK ? bare_json(request, &issue_output_spec, &issue.value)
                             : bare_error(request, status);
}

bare_response *issues_api_delete(bare_request *request)
{
    issue_show_input input;
    bare_status status = issue_show_input_bind(request, &input);
    if (status == BARE_OK) status = issues_delete(bare_request_app_context(request), request,
                                                 bare_request_actor(request), &input);
    health_output output = {.status = BARE_STR("deleted")};
    return status == BARE_OK ? bare_json(request, &health_output_spec, &output)
                             : bare_error(request, status);
}
