// TeamFlow wire protocol constants.
// Source: "Network prog.pdf" (design review); slide numbers are the printed footers.
// Lines marked ASSUMPTION are not fixed by the design and may change.
#ifndef TF_PROTOCOL_H
#define TF_PROTOCOL_H

// ---- Connection --------------------------------------------------------

// ASSUMPTION: port not in the design; 3000 matches the class exercises.
// Main and file sockets connect to the same port; the first REQ tells them apart.
#define TF_DEFAULT_PORT 3000

// ---- Framing (slides 15, 20) -------------------------------------------

#define TF_FRAME_HEADER_SIZE 4              // uint32, big-endian, counts JSON bytes only
#define TF_FRAME_NORMAL_MAX (64 * 1024)     // ordinary frames
#define TF_FRAME_HARD_MAX (256 * 1024)      // SDP frames; anything larger is a protocol error

// ---- Envelope (slides 15, 16) ------------------------------------------

#define TF_KIND_REQ "REQ"
#define TF_KIND_RES "RES"
#define TF_KIND_EVENT "EVENT"

#define TF_STATUS_OK "OK"
#define TF_STATUS_ERROR "ERROR"

// JSON field names
#define TF_F_KIND "kind"
#define TF_F_ID "id"
#define TF_F_TYPE "type"
#define TF_F_DATA "data"
#define TF_F_STATUS "status"
#define TF_F_ERROR "error"
#define TF_F_CODE "code"
#define TF_F_MESSAGE "message"
#define TF_F_OPERATION_ID "operation_id"

// ---- Identity and liveness (slides 19, 30) -----------------------------

#define TF_ID_MAX 9007199254740991LL        // 2^53 - 1, safe JSON integer
#define TF_OPERATION_TTL_SEC (24 * 3600)    // dedup results kept 24 h
#define TF_PING_IDLE_SEC 30                 // client PINGs when idle
#define TF_PING_TIMEOUT_SEC 90              // client reconnects without a reply

// ---- Field limits (slide 20) -------------------------------------------

#define TF_USERNAME_MIN 3
#define TF_USERNAME_MAX 32
#define TF_PASSWORD_MIN 8
#define TF_PASSWORD_MAX 128
#define TF_PROJECT_NAME_MAX 100
#define TF_TITLE_MAX 120
#define TF_DESCRIPTION_MAX 1000
#define TF_TEXT_MAX 2000                    // chat and comment text, min 1

#define TF_CHUNK_RAW_MAX (32 * 1024)        // bytes before base64
#define TF_FILE_MAX (10 * 1024 * 1024)
#define TF_SHA256_HEX_LEN 64
#define TF_TRANSFER_TOKEN_TTL_SEC 60

// Lengths count characters (slide 20); UTF-8 aware counting happens in validation.

// Dates (slide 20): task dates "YYYY-MM-DD", timestamps UTC "YYYY-MM-DDTHH:MM:SSZ"
#define TF_DATE_LEN 10
#define TF_TIMESTAMP_LEN 20

// ---- Enumerations ------------------------------------------------------

// Task status (slides 23, 34; extended with review/QA stages)
#define TF_TASK_NOT_STARTED "NOT_STARTED"
#define TF_TASK_IN_PROGRESS "IN_PROGRESS"
#define TF_TASK_IN_REVIEW "IN_REVIEW"
#define TF_TASK_PASSED "PASSED"
#define TF_TASK_COMPLETED "COMPLETED"

// Invitation status (slide 12)
#define TF_INVITE_PENDING "PENDING"
#define TF_INVITE_ACCEPTED "ACCEPTED"
#define TF_INVITE_DECLINED "DECLINED"

// ---- Request types -----------------------------------------------------

// Liveness (slide 30)
#define TF_REQ_PING "PING"

// Authentication and project reads (slide 21)
#define TF_REQ_REGISTER "REGISTER"
#define TF_REQ_LOGIN "LOGIN"
#define TF_REQ_LOGOUT "LOGOUT"
#define TF_REQ_LIST_PROJECTS "LIST_PROJECTS"
#define TF_REQ_GET_PROJECT "GET_PROJECT"
#define TF_REQ_GET_PROJECT_MEMBERS "GET_PROJECT_MEMBERS"

// Projects and invitations (slide 22)
#define TF_REQ_CREATE_PROJECT "CREATE_PROJECT"
#define TF_REQ_INVITE_MEMBER "INVITE_MEMBER"
#define TF_REQ_LIST_INVITATIONS "LIST_INVITATIONS"
#define TF_REQ_RESPOND_INVITE "RESPOND_INVITE"

// Tasks and sprints (slide 23)
#define TF_REQ_CREATE_TASK "CREATE_TASK"
#define TF_REQ_UPDATE_TASK "UPDATE_TASK"
#define TF_REQ_SET_TASK_STATUS "SET_TASK_STATUS"
#define TF_REQ_GET_TASKS "GET_TASKS"
#define TF_REQ_GET_TASK "GET_TASK"
#define TF_REQ_COMPLETE_SPRINT "COMPLETE_SPRINT"

// Chat and comments (slide 24) + 1-to-1 direct messages
#define TF_REQ_SEND_CHAT "SEND_CHAT"
#define TF_REQ_ADD_COMMENT "ADD_COMMENT"
#define TF_REQ_GET_CHAT_HISTORY "GET_CHAT_HISTORY"
#define TF_REQ_GET_COMMENTS "GET_COMMENTS"
#define TF_REQ_SEND_DM "SEND_DM"
#define TF_REQ_GET_DM_HISTORY "GET_DM_HISTORY"

// Upload: main socket, then file socket (slide 26)
#define TF_REQ_UPLOAD_FILE "UPLOAD_FILE"
#define TF_REQ_GET_TRANSFER_STATUS "GET_TRANSFER_STATUS"
#define TF_REQ_BIND_TRANSFER "BIND_TRANSFER"
#define TF_REQ_FILE_CHUNK "FILE_CHUNK"
#define TF_REQ_FINISH_UPLOAD "FINISH_UPLOAD"
#define TF_REQ_CANCEL_UPLOAD "CANCEL_UPLOAD"

// Download (slide 27)
#define TF_REQ_DOWNLOAD_FILE "DOWNLOAD_FILE"
#define TF_REQ_BIND_DOWNLOAD "BIND_DOWNLOAD"
#define TF_REQ_READ_FILE "READ_FILE"

// Calls and signaling (slides 28, 29)
#define TF_REQ_CREATE_CALL "CREATE_CALL"
#define TF_REQ_JOIN_CALL "JOIN_CALL"
#define TF_REQ_LEAVE_CALL "LEAVE_CALL"
#define TF_REQ_END_CALL "END_CALL"
#define TF_REQ_GET_ACTIVE_CALL "GET_ACTIVE_CALL"
#define TF_REQ_RTC_DESCRIPTION "RTC_DESCRIPTION"
#define TF_REQ_ICE_CANDIDATE "ICE_CANDIDATE"

// ---- Event types -------------------------------------------------------

// Project push (slides 22, 25)
#define TF_EV_INVITATION_CREATED "INVITATION_CREATED"
#define TF_EV_MEMBER_JOINED "MEMBER_JOINED"
#define TF_EV_TASK_CREATED "TASK_CREATED"
#define TF_EV_TASK_UPDATED "TASK_UPDATED"
#define TF_EV_SPRINT_COMPLETED "SPRINT_COMPLETED"
#define TF_EV_CHAT_MESSAGE_CREATED "CHAT_MESSAGE_CREATED"
#define TF_EV_DM_RECEIVED "DM_RECEIVED"
#define TF_EV_COMMENT_ADDED "COMMENT_ADDED"
#define TF_EV_FILE_ATTACHED "FILE_ATTACHED"

// File socket only, not broadcast (slide 27)
#define TF_EV_FILE_CHUNK "FILE_CHUNK"
#define TF_EV_DOWNLOAD_COMPLETE "DOWNLOAD_COMPLETE"
#define TF_EV_TRANSFER_FAILED "TRANSFER_FAILED"

// Calls (slides 28, 32)
#define TF_EV_CALL_STARTED "CALL_STARTED"
#define TF_EV_PARTICIPANT_JOINED "PARTICIPANT_JOINED"
#define TF_EV_PARTICIPANT_LEFT "PARTICIPANT_LEFT"
#define TF_EV_CALL_ENDED "CALL_ENDED"
#define TF_EV_CALL_ERROR "CALL_ERROR"

// ASSUMPTION: slide 29 says remote SDP/ICE "arrives as EVENT" without naming it;
// reuse the request names until the call catalog is fixed (depends on D1).
#define TF_EV_RTC_DESCRIPTION "RTC_DESCRIPTION"
#define TF_EV_ICE_CANDIDATE "ICE_CANDIDATE"

// Best-effort notice before closing on broken framing (slide 31)
#define TF_EV_PROTOCOL_ERROR "PROTOCOL_ERROR"

// ---- Error codes (slides 31, 32) ---------------------------------------

// Keep connection
#define TF_ERR_INVALID_REQUEST "INVALID_REQUEST"
#define TF_ERR_UNKNOWN_TYPE "UNKNOWN_TYPE"
#define TF_ERR_NOT_LOGGED_IN "NOT_LOGGED_IN"
#define TF_ERR_PERMISSION_DENIED "PERMISSION_DENIED"
#define TF_ERR_NOT_FOUND "NOT_FOUND"
#define TF_ERR_USERNAME_TAKEN "USERNAME_TAKEN"
#define TF_ERR_INVALID_CREDENTIALS "INVALID_CREDENTIALS"
#define TF_ERR_INVALID_STATUS "INVALID_STATUS"
#define TF_ERR_VERSION_CONFLICT "VERSION_CONFLICT"
#define TF_ERR_IDEMPOTENCY_CONFLICT "IDEMPOTENCY_CONFLICT"
#define TF_ERR_INVITATION_NOT_PENDING "INVITATION_NOT_PENDING"

// Close connection, discard partial frame
#define TF_ERR_MESSAGE_TOO_LARGE "MESSAGE_TOO_LARGE"
#define TF_ERR_PROTOCOL_ERROR "PROTOCOL_ERROR"

// Files
#define TF_ERR_FILE_TOO_LARGE "FILE_TOO_LARGE"
#define TF_ERR_QUOTA_EXCEEDED "QUOTA_EXCEEDED"
#define TF_ERR_TRANSFER_EXPIRED "TRANSFER_EXPIRED"
#define TF_ERR_INVALID_CHUNK "INVALID_CHUNK"
#define TF_ERR_UPLOAD_INCOMPLETE "UPLOAD_INCOMPLETE"

// Calls
#define TF_ERR_CALL_NOT_ACTIVE "CALL_NOT_ACTIVE"
#define TF_ERR_INVALID_SIGNAL "INVALID_SIGNAL"
#define TF_ERR_SFU_UNAVAILABLE "SFU_UNAVAILABLE"

// Retryable server errors
#define TF_ERR_BUSY "BUSY"
#define TF_ERR_INTERNAL_ERROR "INTERNAL_ERROR"

#endif
